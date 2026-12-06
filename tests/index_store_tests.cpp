#include "doc_finder/index_store.hpp"
#include "doc_finder/query_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cstdint>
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

} // namespace

int main() {
    const auto base_dir = fs::temp_directory_path() / doc_finder::utf8_to_path("doc_finder_存储测试_unicode");
    fs::remove_all(base_dir);
    fs::create_directories(base_dir);

    const auto path = base_dir / doc_finder::utf8_to_path("索引.bin");
    const auto bad_path = base_dir / "bad.bin";

    doc_finder::InvertedIndex original;
    original.add({1, "guide.md", 3, 123456789, 512}, {"inverted", "index", "search"});
    doc_finder::IndexStore store;

    // Save + load roundtrip with Unicode directory & filename
    store.save(path, original);
    assert(store.exists(path));
    // Safe overwrite of existing file
    store.save(path, original);

    const auto loaded = store.load(path);
    assert(loaded.document_count() == 1);
    assert(loaded.term_count() == 3);
    assert(loaded.documents()[0].mtime_ns == 123456789);
    assert(loaded.documents()[0].file_size == 512);

    // Positions survived serialization (exact phrase query works)
    const doc_finder::QueryParser parser;
    const auto phrase = parser.parse("\"inverted index\"");
    assert(phrase.has_value());
    assert(loaded.search_query(*phrase, 10).size() == 1);

    // Corrupted magic rejected
    {
        std::ifstream input(path, std::ios::binary);
        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        bytes[0] = 'X';
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    bool rejected_magic = false;
    try { store.load(bad_path); } catch (const std::runtime_error&) { rejected_magic = true; }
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
    try { store.load(bad_path); } catch (const std::runtime_error&) { rejected_crc = true; }
    assert(rejected_crc);

    // Truncated file rejected
    {
        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        output << "DFI2";
    }
    bool rejected_truncated = false;
    try { store.load(bad_path); } catch (const std::runtime_error&) { rejected_truncated = true; }
    assert(rejected_truncated);

    // Malicious huge posting_count with valid CRC32 must throw runtime_error, NOT OOM bad_alloc
    {
        std::vector<char> crafted;
        crafted.insert(crafted.end(), {'D', 'F', 'I', '2'});
        append_u32_le(crafted, 2); // version
        append_u32_le(crafted, 0); // flags
        append_u32_le(crafted, 1); // 1 doc
        append_u32_le(crafted, 1); // id
        append_u32_le(crafted, 1); // path len
        crafted.push_back('a');
        append_u32_le(crafted, 1); // word_count
        append_u64_le(crafted, 0); // mtime
        append_u64_le(crafted, 1); // size
        append_u32_le(crafted, 1); // 1 term
        append_u32_le(crafted, 1); // term len
        crafted.push_back('x');
        append_u32_le(crafted, 0x7FFFFFFFu); // huge posting_count!
        const std::uint32_t crc = doc_finder::IndexStore::crc32(crafted.data(), crafted.size());
        append_u32_le(crafted, crc);

        std::ofstream output(bad_path, std::ios::binary | std::ios::trunc);
        output.write(crafted.data(), static_cast<std::streamsize>(crafted.size()));
    }
    bool rejected_huge_posting = false;
    try { store.load(bad_path); } catch (const std::runtime_error&) { rejected_huge_posting = true; }
    assert(rejected_huge_posting);

    store.clear(path);
    assert(!store.exists(path));
    fs::remove_all(base_dir);

    std::cout << "index_store_tests: passed\n";
    return 0;
}
