#include "doc_finder/index_store.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

namespace doc_finder {
namespace {

constexpr char kMagic[] = "DFI2";
constexpr std::uint32_t kVersion = 2;
constexpr std::uint32_t kFlags = 0;
constexpr std::size_t kHeaderSize = 12; // 4 magic + 4 version + 4 flags
constexpr std::size_t kTrailerSize = 4; // 4 crc32
constexpr std::size_t kMinDocumentBytes = 4 + 4 + 4 + 8 + 8;
constexpr std::size_t kMinPostingBytes = 4 + 4 + 4;

void append_u32_le(std::vector<char>& buffer, std::uint32_t value) {
    buffer.push_back(static_cast<char>(value & 0xFFu));
    buffer.push_back(static_cast<char>((value >> 8) & 0xFFu));
    buffer.push_back(static_cast<char>((value >> 16) & 0xFFu));
    buffer.push_back(static_cast<char>((value >> 24) & 0xFFu));
}

void append_u64_le(std::vector<char>& buffer, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        buffer.push_back(static_cast<char>((value >> shift) & 0xFFu));
    }
}

void append_i64_le(std::vector<char>& buffer, std::int64_t value) {
    append_u64_le(buffer, static_cast<std::uint64_t>(value));
}

void append_string(std::vector<char>& buffer, const std::string& value) {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("index string is too long");
    }
    append_u32_le(buffer, static_cast<std::uint32_t>(value.size()));
    buffer.insert(buffer.end(), value.begin(), value.end());
}

std::uint32_t read_u32_le(const std::vector<char>& bytes, std::size_t& offset, std::size_t limit) {
    if (limit - offset < 4) {
        throw std::runtime_error("truncated index");
    }
    const std::uint32_t b0 = static_cast<unsigned char>(bytes[offset]);
    const std::uint32_t b1 = static_cast<unsigned char>(bytes[offset + 1]);
    const std::uint32_t b2 = static_cast<unsigned char>(bytes[offset + 2]);
    const std::uint32_t b3 = static_cast<unsigned char>(bytes[offset + 3]);
    offset += 4;
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

std::uint64_t read_u64_le(const std::vector<char>& bytes, std::size_t& offset, std::size_t limit) {
    if (limit - offset < 8) {
        throw std::runtime_error("truncated index");
    }
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= (static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + static_cast<std::size_t>(i)]))
                  << (i * 8));
    }
    offset += 8;
    return value;
}

std::int64_t read_i64_le(const std::vector<char>& bytes, std::size_t& offset, std::size_t limit) {
    return static_cast<std::int64_t>(read_u64_le(bytes, offset, limit));
}

std::string read_string(const std::vector<char>& bytes, std::size_t& offset, std::size_t limit) {
    const std::uint32_t length = read_u32_le(bytes, offset, limit);
    if (length > limit - offset) {
        throw std::runtime_error("invalid index string length");
    }
    std::string value(bytes.data() + offset, bytes.data() + offset + length);
    offset += length;
    return value;
}

} // namespace

std::uint32_t IndexStore::crc32(const char* data, std::size_t length) {
    static const std::array<std::uint32_t, 256> kTable = []() {
        std::array<std::uint32_t, 256> table{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit) {
                c = (c & 1u) != 0u ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        return table;
    }();

    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < length; ++i) {
        const std::uint8_t byte = static_cast<std::uint8_t>(static_cast<unsigned char>(data[i]));
        crc = kTable[(crc ^ byte) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

void IndexStore::save(const std::filesystem::path& path, const InvertedIndex& index) const {
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }

    std::vector<char> buffer;
    buffer.reserve(1024);
    buffer.insert(buffer.end(), kMagic, kMagic + 4);
    append_u32_le(buffer, kVersion);
    append_u32_le(buffer, kFlags);

    const auto& documents = index.documents();
    append_u32_le(buffer, static_cast<std::uint32_t>(documents.size()));
    for (const auto& doc : documents) {
        append_u32_le(buffer, doc.id);
        append_string(buffer, doc.path);
        append_u32_le(buffer, doc.word_count);
        append_i64_le(buffer, doc.mtime_ns);
        append_u64_le(buffer, doc.file_size);
    }

    // Write terms in deterministic sorted order for reproducible binary files.
    const auto& postings = index.postings();
    std::vector<std::string> sorted_terms;
    sorted_terms.reserve(postings.size());
    for (const auto& [term, list] : postings) {
        (void)list;
        sorted_terms.push_back(term);
    }
    std::sort(sorted_terms.begin(), sorted_terms.end());

    append_u32_le(buffer, static_cast<std::uint32_t>(sorted_terms.size()));
    for (const auto& term : sorted_terms) {
        const auto& list = postings.at(term);
        append_string(buffer, term);
        append_u32_le(buffer, static_cast<std::uint32_t>(list.size()));
        for (const auto& posting : list) {
            append_u32_le(buffer, posting.document_id);
            append_u32_le(buffer, posting.term_frequency);
            append_u32_le(buffer, static_cast<std::uint32_t>(posting.positions.size()));
            for (const std::uint32_t pos : posting.positions) {
                append_u32_le(buffer, pos);
            }
        }
    }

    const std::uint32_t checksum = crc32(buffer.data(), buffer.size());
    append_u32_le(buffer, checksum);

    // Preserve std::filesystem::path (wide path on Windows) to support Unicode paths.
    std::filesystem::path temporary = path;
    temporary += ".tmp";

    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot create index: " + path_to_utf8(path));
        }
        output.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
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

InvertedIndex IndexStore::load(const std::filesystem::path& path) const {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("index does not exist: " + path_to_utf8(path));
    }

    const std::vector<char> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (bytes.size() < kHeaderSize + kTrailerSize) {
        throw std::runtime_error("truncated index");
    }
    if (!std::equal(bytes.begin(), bytes.begin() + 4, kMagic)) {
        throw std::runtime_error("invalid index magic");
    }

    const std::size_t payload_end = bytes.size() - kTrailerSize;
    std::size_t crc_offset = payload_end;
    const std::uint32_t expected_crc = read_u32_le(bytes, crc_offset, bytes.size());
    const std::uint32_t actual_crc = crc32(bytes.data(), payload_end);
    if (actual_crc != expected_crc) {
        throw std::runtime_error("index checksum mismatch (corrupted data)");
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

    const std::uint32_t document_count = read_u32_le(bytes, offset, payload_end);
    if (document_count > (payload_end - offset) / kMinDocumentBytes) {
        throw std::runtime_error("invalid document count");
    }

    std::vector<Document> documents;
    documents.reserve(document_count);
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(document_count);

    for (std::uint32_t i = 0; i < document_count; ++i) {
        Document doc;
        doc.id = read_u32_le(bytes, offset, payload_end);
        doc.path = read_string(bytes, offset, payload_end);
        doc.word_count = read_u32_le(bytes, offset, payload_end);
        doc.mtime_ns = read_i64_le(bytes, offset, payload_end);
        doc.file_size = read_u64_le(bytes, offset, payload_end);
        if (!ids.insert(doc.id).second) {
            throw std::runtime_error("duplicate document id");
        }
        documents.push_back(std::move(doc));
    }

    const std::uint32_t term_count = read_u32_le(bytes, offset, payload_end);
    if (term_count > (payload_end - offset) / 8) {
        throw std::runtime_error("invalid term count");
    }

    std::unordered_map<std::string, std::vector<Posting>> postings;
    postings.reserve(term_count);

    for (std::uint32_t i = 0; i < term_count; ++i) {
        std::string term = read_string(bytes, offset, payload_end);
        const std::uint32_t posting_count = read_u32_le(bytes, offset, payload_end);
        if (posting_count > (payload_end - offset) / kMinPostingBytes) {
            throw std::runtime_error("invalid posting count");
        }
        auto& values = postings[std::move(term)];
        values.reserve(posting_count);

        for (std::uint32_t j = 0; j < posting_count; ++j) {
            Posting posting;
            posting.document_id = read_u32_le(bytes, offset, payload_end);
            posting.term_frequency = read_u32_le(bytes, offset, payload_end);
            if (ids.find(posting.document_id) == ids.end()) {
                throw std::runtime_error("posting references unknown document");
            }
            const std::uint32_t pos_count = read_u32_le(bytes, offset, payload_end);
            if (pos_count > (payload_end - offset) / 4) {
                throw std::runtime_error("invalid position count");
            }
            posting.positions.reserve(pos_count);
            for (std::uint32_t p = 0; p < pos_count; ++p) {
                posting.positions.push_back(read_u32_le(bytes, offset, payload_end));
            }
            values.push_back(std::move(posting));
        }
    }

    if (offset != payload_end) {
        throw std::runtime_error("unexpected trailing index data");
    }

    return InvertedIndex::from_serialized(std::move(documents), std::move(postings));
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
