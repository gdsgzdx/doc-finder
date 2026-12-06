#include "doc_finder/index_store.hpp"

#include "doc_finder/mapped_file.hpp"
#include "doc_finder/varint_codec.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace doc_finder {
namespace {

constexpr char kMagic[] = "DFI3";
constexpr std::uint32_t kVersion = 3;
constexpr std::uint32_t kFlags = 0;
constexpr std::size_t kHeaderSize = 44; // 4 magic + 4 version + 4 flags + 4 * u64 section offsets/sizes
constexpr std::size_t kTrailerSize = 4; // 4 crc32
constexpr std::size_t kMinDocumentBytes = 4 + 4 + 4 + 8 + 8; // id + path_len + word_count + mtime + size
constexpr std::size_t kMinDictEntryBytes = 4 + 8 + 4 + 4 + 8; // term_len + offset + byte_len + df + max_bm25

void append_u32_le(std::vector<std::uint8_t>& buffer, std::uint32_t value) {
    buffer.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    buffer.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
}

void write_u64_le_at(std::vector<std::uint8_t>& buffer, std::size_t offset, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        buffer[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFu);
    }
}

void append_u64_le(std::vector<std::uint8_t>& buffer, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        buffer.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

void append_i64_le(std::vector<std::uint8_t>& buffer, std::int64_t value) {
    append_u64_le(buffer, static_cast<std::uint64_t>(value));
}

void append_f64_le(std::vector<std::uint8_t>& buffer, double value) {
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value), "IEEE 754 double must be 64 bits");
    std::memcpy(&bits, &value, sizeof(bits));
    append_u64_le(buffer, bits);
}

void append_string(std::vector<std::uint8_t>& buffer, const std::string& value) {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("index string is too long");
    }
    append_u32_le(buffer, static_cast<std::uint32_t>(value.size()));
    buffer.insert(buffer.end(),
                  reinterpret_cast<const std::uint8_t*>(value.data()),
                  reinterpret_cast<const std::uint8_t*>(value.data()) + value.size());
}

std::uint32_t read_u32_le(const std::uint8_t* bytes, std::size_t& offset, std::size_t limit) {
    if (limit - offset < 4) {
        throw std::runtime_error("truncated index");
    }
    const std::uint32_t b0 = bytes[offset];
    const std::uint32_t b1 = bytes[offset + 1];
    const std::uint32_t b2 = bytes[offset + 2];
    const std::uint32_t b3 = bytes[offset + 3];
    offset += 4;
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

std::uint64_t read_u64_le(const std::uint8_t* bytes, std::size_t& offset, std::size_t limit) {
    if (limit - offset < 8) {
        throw std::runtime_error("truncated index");
    }
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= (static_cast<std::uint64_t>(bytes[offset + static_cast<std::size_t>(i)]) << (i * 8));
    }
    offset += 8;
    return value;
}

std::int64_t read_i64_le(const std::uint8_t* bytes, std::size_t& offset, std::size_t limit) {
    return static_cast<std::int64_t>(read_u64_le(bytes, offset, limit));
}

double read_f64_le(const std::uint8_t* bytes, std::size_t& offset, std::size_t limit) {
    const std::uint64_t bits = read_u64_le(bytes, offset, limit);
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::string read_string(const std::uint8_t* bytes, std::size_t& offset, std::size_t limit) {
    const std::uint32_t length = read_u32_le(bytes, offset, limit);
    if (length > limit - offset) {
        throw std::runtime_error("invalid index string length");
    }
    std::string value(reinterpret_cast<const char*>(bytes + offset), length);
    offset += length;
    return value;
}

} // namespace

std::uint32_t IndexStore::crc32(const char* data, std::size_t length) {
    using Table8 = std::array<std::array<std::uint32_t, 256>, 8>;
    static const Table8 kTables = []() {
        Table8 tables{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit) {
                c = (c & 1u) != 0u ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            tables[0][i] = c;
        }
        for (std::size_t t = 1; t < 8; ++t) {
            for (std::uint32_t i = 0; i < 256; ++i) {
                const std::uint32_t prev = tables[t - 1][i];
                tables[t][i] = (prev >> 8) ^ tables[0][prev & 0xFFu];
            }
        }
        return tables;
    }();

    const auto* ptr = reinterpret_cast<const std::uint8_t*>(data);
    std::uint32_t crc = 0xFFFFFFFFu;
    std::size_t i = 0;

    while (i + 8 <= length) {
        const std::uint32_t lo =
            static_cast<std::uint32_t>(ptr[i]) |
            (static_cast<std::uint32_t>(ptr[i + 1]) << 8) |
            (static_cast<std::uint32_t>(ptr[i + 2]) << 16) |
            (static_cast<std::uint32_t>(ptr[i + 3]) << 24);
        const std::uint32_t hi =
            static_cast<std::uint32_t>(ptr[i + 4]) |
            (static_cast<std::uint32_t>(ptr[i + 5]) << 8) |
            (static_cast<std::uint32_t>(ptr[i + 6]) << 16) |
            (static_cast<std::uint32_t>(ptr[i + 7]) << 24);

        crc ^= lo;
        crc = kTables[7][crc & 0xFFu] ^
              kTables[6][(crc >> 8) & 0xFFu] ^
              kTables[5][(crc >> 16) & 0xFFu] ^
              kTables[4][(crc >> 24) & 0xFFu] ^
              kTables[3][hi & 0xFFu] ^
              kTables[2][(hi >> 8) & 0xFFu] ^
              kTables[1][(hi >> 16) & 0xFFu] ^
              kTables[0][(hi >> 24) & 0xFFu];
        i += 8;
    }

    while (i < length) {
        crc = kTables[0][(crc ^ ptr[i]) & 0xFFu] ^ (crc >> 8);
        ++i;
    }
    return crc ^ 0xFFFFFFFFu;
}

std::size_t IndexStore::estimate_uncompressed_size(const InvertedIndex& index) {
    // Exact uncompressed DFI2 binary size (fixed-width u32 doc_id, tf, pos_count, positions).
    std::size_t bytes = 12 + 4; // DFI2 header + CRC32 trailer
    const auto& documents = index.documents();
    bytes += 4; // doc_count
    for (const auto& doc : documents) {
        bytes += 4 + 4 + doc.path.size() + 4 + 8 + 8;
    }

    bytes += 4; // term_count
    if (!index.is_mapped()) {
        for (const auto& [term, list] : index.postings()) {
            bytes += 4 + term.size() + 4;
            for (const auto& posting : list) {
                bytes += 4 + 4 + 4 + posting.positions.size() * 4;
            }
        }
    } else {
        // If called on a mapped index, count exact raw postings by summing df & total_word_count.
        for (const auto& [term, entry] : index.mapped_dictionary()) {
            bytes += 4 + term.size() + 4;
            bytes += static_cast<std::size_t>(entry.df) * 12;
        }
        bytes += index.total_word_count() * 4;
    }
    return bytes;
}

void IndexStore::save(const std::filesystem::path& path, const InvertedIndex& index) const {
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }

    const auto& documents = index.documents();
    if (documents.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("document count exceeds u32 limit");
    }

    // Build doc_id -> word_count lookup for exact max_bm25 calculation.
    std::unordered_map<std::uint32_t, std::uint32_t> doc_lengths;
    doc_lengths.reserve(documents.size());
    for (const auto& doc : documents) {
        doc_lengths[doc.id] = doc.word_count;
    }

    const std::size_t total_docs = documents.size();
    const double avgdl = index.average_document_length();

    // Collect terms in deterministic sorted order for reproducible binary files.
    std::vector<std::string> sorted_terms;
    if (index.is_mapped()) {
        const auto& dict = index.mapped_dictionary();
        sorted_terms.reserve(dict.size());
        for (const auto& [term, entry] : dict) {
            (void)entry;
            sorted_terms.push_back(term);
        }
    } else {
        const auto& postings = index.postings();
        sorted_terms.reserve(postings.size());
        for (const auto& [term, list] : postings) {
            if (!list.empty()) {
                sorted_terms.push_back(term);
            }
        }
    }
    std::sort(sorted_terms.begin(), sorted_terms.end());

    if (sorted_terms.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("term count exceeds u32 limit");
    }

    // Encode compressed postings first so we know exact relative offsets and byte lengths.
    struct EncodedTermMeta {
        std::uint64_t rel_offset{};
        std::uint32_t byte_len{};
        std::uint32_t df{};
        double max_bm25{};
    };

    std::vector<EncodedTermMeta> term_metas;
    term_metas.reserve(sorted_terms.size());
    std::vector<std::uint8_t> postings_blob;
    postings_blob.reserve(index.total_word_count() * 2 + sorted_terms.size() * 8);

    if (index.is_mapped()) {
        // Fallback if saving a mapped index to another path: re-serialize via materialized copy.
        InvertedIndex copy = index;
        copy.detach_mapped_file();
        save(path, copy);
        return;
    }

    const auto& postings_map = index.postings();
    for (const auto& term : sorted_terms) {
        const auto& list = postings_map.at(term);
        if (list.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("posting list size exceeds u32 limit");
        }

        const std::size_t start_offset = postings_blob.size();
        encode_posting_list(postings_blob, list);
        const std::size_t encoded_len = postings_blob.size() - start_offset;
        if (encoded_len > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("compressed posting list exceeds u32 byte limit");
        }

        double max_score = 0.0;
        for (const auto& posting : list) {
            const auto it = doc_lengths.find(posting.document_id);
            const std::uint32_t word_count = (it != doc_lengths.end()) ? it->second : 0u;
            const double score = InvertedIndex::compute_bm25(
                total_docs, avgdl, list.size(), posting.term_frequency, word_count);
            if (score > max_score) {
                max_score = score;
            }
        }

        term_metas.push_back({
            static_cast<std::uint64_t>(start_offset),
            static_cast<std::uint32_t>(encoded_len),
            static_cast<std::uint32_t>(list.size()),
            max_score
        });
    }

    // Assemble final DFI3 buffer: Header + Documents + Dictionary + Compressed Postings + CRC32.
    std::vector<std::uint8_t> buffer;
    buffer.reserve(kHeaderSize + documents.size() * 48 + sorted_terms.size() * 40 + postings_blob.size() + kTrailerSize);

    // 1. Header (44 bytes; section offsets patched below).
    buffer.insert(buffer.end(),
                  reinterpret_cast<const std::uint8_t*>(kMagic),
                  reinterpret_cast<const std::uint8_t*>(kMagic) + 4);
    append_u32_le(buffer, kVersion);
    append_u32_le(buffer, kFlags);
    append_u64_le(buffer, kHeaderSize); // doc_section_offset
    append_u64_le(buffer, 0);           // dict_section_offset placeholder
    append_u64_le(buffer, 0);           // postings_section_offset placeholder
    append_u64_le(buffer, static_cast<std::uint64_t>(postings_blob.size()));

    // 2. Document Table.
    append_u32_le(buffer, static_cast<std::uint32_t>(documents.size()));
    for (const auto& doc : documents) {
        append_u32_le(buffer, doc.id);
        append_string(buffer, doc.path);
        append_u32_le(buffer, doc.word_count);
        append_i64_le(buffer, doc.mtime_ns);
        append_u64_le(buffer, doc.file_size);
    }

    // 3. Term Dictionary (compute exact postings_section_offset beforehand).
    const std::uint64_t dict_section_offset = static_cast<std::uint64_t>(buffer.size());
    std::uint64_t dict_size = 4; // term_count
    for (const auto& term : sorted_terms) {
        dict_size += 4 + term.size() + 8 + 4 + 4 + 8;
    }
    const std::uint64_t postings_section_offset = dict_section_offset + dict_size;

    write_u64_le_at(buffer, 20, dict_section_offset);
    write_u64_le_at(buffer, 28, postings_section_offset);

    append_u32_le(buffer, static_cast<std::uint32_t>(sorted_terms.size()));
    for (std::size_t i = 0; i < sorted_terms.size(); ++i) {
        const auto& meta = term_metas[i];
        append_string(buffer, sorted_terms[i]);
        append_u64_le(buffer, postings_section_offset + meta.rel_offset);
        append_u32_le(buffer, meta.byte_len);
        append_u32_le(buffer, meta.df);
        append_f64_le(buffer, meta.max_bm25);
    }

    // 4. Compressed Postings Section.
    buffer.insert(buffer.end(), postings_blob.begin(), postings_blob.end());

    // 5. IEEE 802.3 CRC32 Trailer.
    const std::uint32_t checksum = crc32(reinterpret_cast<const char*>(buffer.data()), buffer.size());
    append_u32_le(buffer, checksum);

    // Atomic replacement via .tmp (+ .bak fallback on Windows).
    std::filesystem::path temporary = path;
    temporary += ".tmp";

    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot create index: " + path_to_utf8(path));
        }
        output.write(reinterpret_cast<const char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        output.flush();
        if (!output) {
            throw std::runtime_error("cannot write index: " + path_to_utf8(path));
        }
    }

    std::error_code ec;
    std::filesystem::rename(temporary, path, ec);
    if (!ec) {
        return;
    }

    // Windows fallback when target already exists: swap via backup so existing index is not lost.
    std::filesystem::path backup = path;
    backup += ".bak";
    std::error_code remove_ec;
    std::filesystem::remove(backup, remove_ec);

    bool moved_existing = false;
    if (std::filesystem::exists(path, remove_ec)) {
        std::error_code backup_ec;
        std::filesystem::rename(path, backup, backup_ec);
        if (backup_ec) {
            std::filesystem::remove(temporary, remove_ec);
            throw std::runtime_error("cannot backup existing index: " + backup_ec.message());
        }
        moved_existing = true;
    }

    ec.clear();
    std::filesystem::rename(temporary, path, ec);
    if (ec) {
        if (moved_existing) {
            std::error_code restore_ec;
            std::filesystem::rename(backup, path, restore_ec);
        }
        std::filesystem::remove(temporary, remove_ec);
        throw std::runtime_error("cannot replace index: " + ec.message());
    }
    if (moved_existing) {
        std::filesystem::remove(backup, remove_ec);
    }
}

InvertedIndex IndexStore::open_mapped(const std::filesystem::path& path, bool verify_crc) const {
    auto mapped = std::make_shared<MappedFile>(MappedFile::open(path));
    const std::uint8_t* bytes = mapped->data();
    const std::size_t total_size = mapped->size();

    if (total_size < kHeaderSize + kTrailerSize || bytes == nullptr) {
        throw std::runtime_error("truncated index");
    }
    if (std::memcmp(bytes, kMagic, 4) != 0) {
        throw std::runtime_error("invalid index magic");
    }

    const std::size_t payload_end = total_size - kTrailerSize;
    if (verify_crc) {
        std::size_t crc_offset = payload_end;
        const std::uint32_t expected_crc = read_u32_le(bytes, crc_offset, total_size);
        const std::uint32_t actual_crc = crc32(reinterpret_cast<const char*>(bytes), payload_end);
        if (actual_crc != expected_crc) {
            throw std::runtime_error("index checksum mismatch (corrupted data)");
        }
    }

    std::size_t offset = 4;
    const std::uint32_t version = read_u32_le(bytes, offset, payload_end);
    if (version != kVersion) {
        throw std::runtime_error("unsupported index version");
    }
    const std::uint32_t flags = read_u32_le(bytes, offset, payload_end);
    if (flags != kFlags) {
        throw std::runtime_error("unsupported index flags");
    }

    const std::uint64_t doc_section_offset = read_u64_le(bytes, offset, payload_end);
    const std::uint64_t dict_section_offset = read_u64_le(bytes, offset, payload_end);
    const std::uint64_t postings_section_offset = read_u64_le(bytes, offset, payload_end);
    const std::uint64_t postings_section_size = read_u64_le(bytes, offset, payload_end);

    if (doc_section_offset != kHeaderSize ||
        dict_section_offset < doc_section_offset ||
        dict_section_offset > payload_end ||
        postings_section_offset < dict_section_offset ||
        postings_section_offset > payload_end ||
        postings_section_size > payload_end - postings_section_offset ||
        postings_section_offset + postings_section_size != payload_end) {
        throw std::runtime_error("invalid index section offsets");
    }

    // Parse Document Table.
    offset = static_cast<std::size_t>(doc_section_offset);
    const auto dict_limit = static_cast<std::size_t>(dict_section_offset);
    const std::uint32_t document_count = read_u32_le(bytes, offset, dict_limit);
    if (document_count > (dict_limit - offset) / kMinDocumentBytes) {
        throw std::runtime_error("invalid document count");
    }

    std::vector<Document> documents;
    documents.reserve(document_count);
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(document_count);

    for (std::uint32_t i = 0; i < document_count; ++i) {
        Document doc;
        doc.id = read_u32_le(bytes, offset, dict_limit);
        doc.path = read_string(bytes, offset, dict_limit);
        doc.word_count = read_u32_le(bytes, offset, dict_limit);
        doc.mtime_ns = read_i64_le(bytes, offset, dict_limit);
        doc.file_size = read_u64_le(bytes, offset, dict_limit);
        if (!ids.insert(doc.id).second) {
            throw std::runtime_error("duplicate document id");
        }
        documents.push_back(std::move(doc));
    }

    if (offset != dict_limit) {
        throw std::runtime_error("unexpected trailing data in document section");
    }

    // Parse Term Dictionary only (postings stay compressed in mmap and are decoded on demand).
    const auto postings_start = static_cast<std::size_t>(postings_section_offset);
    const std::uint32_t term_count = read_u32_le(bytes, offset, postings_start);
    if (term_count > (postings_start - offset) / kMinDictEntryBytes) {
        throw std::runtime_error("invalid term count");
    }

    std::unordered_map<std::string, TermDictionaryEntry> dictionary;
    dictionary.reserve(term_count);

    for (std::uint32_t i = 0; i < term_count; ++i) {
        std::string term = read_string(bytes, offset, postings_start);
        TermDictionaryEntry entry;
        entry.file_offset = read_u64_le(bytes, offset, postings_start);
        entry.byte_len = read_u32_le(bytes, offset, postings_start);
        entry.df = read_u32_le(bytes, offset, postings_start);
        entry.max_bm25 = read_f64_le(bytes, offset, postings_start);

        if (entry.df == 0 ||
            entry.file_offset < postings_section_offset ||
            entry.file_offset > payload_end ||
            entry.byte_len > payload_end - entry.file_offset ||
            entry.df > entry.byte_len / 2 ||
            entry.df > document_count ||
            !std::isfinite(entry.max_bm25) ||
            entry.max_bm25 < 0.0) {
            throw std::runtime_error("invalid dictionary entry bounds");
        }

        if (!dictionary.emplace(std::move(term), entry).second) {
            throw std::runtime_error("duplicate term in dictionary");
        }
    }

    if (offset != postings_start) {
        throw std::runtime_error("unexpected trailing data in dictionary section");
    }

    return InvertedIndex::from_mapped(
        std::static_pointer_cast<const MappedFile>(std::move(mapped)),
        std::move(documents),
        std::move(dictionary));
}

InvertedIndex IndexStore::load(const std::filesystem::path& path) const {
    InvertedIndex index = open_mapped(path, true);
    index.detach_mapped_file();
    return index;
}

bool IndexStore::exists(const std::filesystem::path& path) const {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

void IndexStore::clear(const std::filesystem::path& path) const {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec) {
        throw std::runtime_error("cannot clear index: " + ec.message());
    }
}

} // namespace doc_finder
