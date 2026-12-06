#include "doc_finder/index_store.hpp"
#include "doc_finder/query_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void append_u32_le(std::vector<char>& buf, std::uint32_t v) {
    buf.push_back(static_cast<char>(v & 0xFFu));
    buf.push_back(static_cast<char>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<char>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<char>((v >> 24) & 0xFFu));
}

void append_u64_le(std::vector<char>& buf, std::uint64_t v) {
    for (int s = 0; s < 64; s += 8) {
        buf.push_back(static_cast<char>((v >> s) & 0xFFu));
    }
}

void append_f64_le(std::vector<char>& buf, double v) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    append_u64_le(buf, bits);
}

} // namespace

int main() {
    // Verify standard IEEE 802.3 CRC32 check value for "123456789".
    assert(doc_finder::IndexStore::crc32("123456789", 9) == 0xCBF43926u);

    const auto base_dir = fs::temp_directory_path() / doc_finder::utf8_to_path("doc_finder_存储测试_unicode");
    fs::remove_all(base_dir);
    fs::create_directories(base_dir);

    const auto path = base_dir / doc_finder::utf8_to_path("索引.bin");
    const auto bad_path = base_dir / "bad.bin";

    doc_finder::InvertedIndex original;
    original.add({1, "guide.md", 3, 123456789, 512}, {"inverted", "index", "search"});
    for (std::uint32_t id = 2; id <= 60; ++id) {
        std::vector<std::string> tokens;
        for (int k = 0; k < 20; ++k) {
            tokens.push_back((k % 2 == 0) ? "inverted" : "index");
        }
        tokens.push_back("doc" + std::to_string(id));
        original.add({id, "doc_" + std::to_string(id) + ".md",
                      static_cast<std::uint32_t>(tokens.size()),
                      123456789 + static_cast<std::int64_t>(id),
                      256 + id},
                     tokens);
    }

    doc_finder::IndexStore store;

    // Save + load roundtrip with Unicode directory & filename
    store.save(path, original);
    assert(store.exists(path));
    // Safe overwrite of existing file
    store.save(path, original);

    // DFI3 Varint+Delta compression must reduce size substantially vs uncompressed DFI2
    const auto compressed_bytes = fs::file_size(path);
    const auto raw_bytes = doc_finder::IndexStore::estimate_uncompressed_size(original);
    assert(compressed_bytes < raw_bytes);

    // On-demand mmap open: decodes 0 postings initially, queries decode only hit terms,
    // and detach_mapped_file() safely frees Windows handle before atomic overwrite.
    {
        auto mapped = store.open_mapped(path, true);
        assert(mapped.is_mapped());
        assert(mapped.document_count() == 60);
        assert(mapped.term_count() == original.term_count());
        assert(mapped.decoded_term_count() == 0);
        assert(mapped.documents()[0].mtime_ns == 123456789);
        assert(mapped.documents()[0].file_size == 512);

        const auto dict_it = mapped.mapped_dictionary().find("inverted");
        assert(dict_it != mapped.mapped_dictionary().end());
        assert(dict_it->second.df == 60);
        assert(dict_it->second.byte_len > 0);
        assert(std::isfinite(dict_it->second.max_bm25) && dict_it->second.max_bm25 > 0.0);

        const doc_finder::QueryParser parser;
        const auto phrase = parser.parse("\"inverted index\"");
        assert(phrase.has_value());
        doc_finder::SearchStats stats{};
        const auto phrase_hits = mapped.search_query(*phrase, 10, &stats);
        assert(phrase_hits.size() == 10);
        assert(stats.decoded_terms == 2); // Only "inverted" and "index" decoded!

        // Detach Windows mmap handle and verify atomic replacement succeeds immediately
        mapped.detach_mapped_file();
        assert(!mapped.is_mapped());
        assert(mapped.decoded_term_count() == original.term_count());
        store.save(path, mapped);
    }

    const auto loaded = store.load(path);
    assert(!loaded.is_mapped());
    assert(loaded.document_count() == 60);
    assert(loaded.term_count() == original.term_count());

    // Corrupted magic rejected
    {
        std::ifstream input(path, std::ios::binary);
        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        bytes[0] = 'X';
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    bool rejected_magic = false;
    try { store.open_mapped(bad_path); } catch (const std::runtime_error&) { rejected_magic = true; }
    assert(rejected_magic);

    // Corrupted payload byte rejected by CRC32 checksum
    {
        std::ifstream input(path, std::ios::binary);
        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        bytes[bytes.size() / 2] ^= 0x55;
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    bool rejected_crc = false;
    try { store.open_mapped(bad_path); } catch (const std::runtime_error&) { rejected_crc = true; }
    assert(rejected_crc);

    // Truncated file rejected
    {
        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        output << "DFI3";
    }
    bool rejected_truncated = false;
    try { store.open_mapped(bad_path); } catch (const std::runtime_error&) { rejected_truncated = true; }
    assert(rejected_truncated);

    // Malicious huge df with valid CRC32 in DFI3 must throw runtime_error, NOT OOM bad_alloc
    {
        std::vector<char> crafted;
        crafted.insert(crafted.end(), {'D', 'F', 'I', '3'});
        append_u32_le(crafted, 3); // version
        append_u32_le(crafted, 0); // flags
        const std::uint64_t doc_off = 44;
        const std::uint64_t dict_off = doc_off + 4 + (4 + 4 + 1 + 4 + 8 + 8); // 44 + 33 = 77
        const std::uint64_t post_off = dict_off + 4 + (4 + 1 + 8 + 4 + 4 + 8); // 77 + 33 = 110
        const std::uint64_t post_sz = 3;
        append_u64_le(crafted, doc_off);
        append_u64_le(crafted, dict_off);
        append_u64_le(crafted, post_off);
        append_u64_le(crafted, post_sz);
        // Document section (1 doc)
        append_u32_le(crafted, 1);
        append_u32_le(crafted, 1);
        append_u32_le(crafted, 1);
        crafted.push_back('a');
        append_u32_le(crafted, 1);
        append_u64_le(crafted, 0);
        append_u64_le(crafted, 1);
        // Dictionary section (1 term with malicious df = 0x7FFFFFFF)
        append_u32_le(crafted, 1);
        append_u32_le(crafted, 1);
        crafted.push_back('x');
        append_u64_le(crafted, post_off);
        append_u32_le(crafted, 3);
        append_u32_le(crafted, 0x7FFFFFFFu); // malicious df!
        append_f64_le(crafted, 1.0);
        // Postings bytes (3 bytes)
        crafted.push_back(1);
        crafted.push_back(2);
        crafted.push_back(0);
        const std::uint32_t crc = doc_finder::IndexStore::crc32(crafted.data(), crafted.size());
        append_u32_le(crafted, crc);

        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        output.write(crafted.data(), static_cast<std::streamsize>(crafted.size()));
    }
    bool rejected_huge_df = false;
    try { store.open_mapped(bad_path); } catch (const std::runtime_error&) { rejected_huge_df = true; }
    assert(rejected_huge_df);

    store.clear(path);
    assert(!store.exists(path));
    fs::remove_all(base_dir);

    std::cout << "index_store_tests: passed\n";
    return 0;
}
