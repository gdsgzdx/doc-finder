#pragma once

#include "doc_finder/document.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace doc_finder {

struct LightPosting {
    std::uint32_t document_id{};
    std::uint32_t term_frequency{};
};

inline void encode_varint_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    while (value >= 0x80u) {
        out.push_back(static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u));
        value >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

inline void encode_varint_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    while (value >= 0x80u) {
        out.push_back(static_cast<std::uint8_t>((value & 0x7Fu) | 0x80u));
        value >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

inline std::uint32_t decode_varint_u32(const std::uint8_t* data, std::size_t size, std::size_t& offset) {
    std::uint32_t result = 0;
    unsigned int shift = 0;
    for (int i = 0; i < 5; ++i) {
        if (offset >= size) {
            throw std::runtime_error("truncated varint32 in posting list");
        }
        const std::uint8_t byte = data[offset++];
        if (i == 4 && (byte & 0xF0u) != 0u) {
            throw std::runtime_error("varint32 overflow in posting list");
        }
        result |= static_cast<std::uint32_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0u) {
            return result;
        }
        shift += 7;
    }
    throw std::runtime_error("unterminated varint32 in posting list");
}

inline std::uint64_t decode_varint_u64(const std::uint8_t* data, std::size_t size, std::size_t& offset) {
    std::uint64_t result = 0;
    unsigned int shift = 0;
    for (int i = 0; i < 10; ++i) {
        if (offset >= size) {
            throw std::runtime_error("truncated varint64 in posting list");
        }
        const std::uint8_t byte = data[offset++];
        if (i == 9 && byte > 1u) {
            throw std::runtime_error("varint64 overflow in posting list");
        }
        result |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0u) {
            return result;
        }
        shift += 7;
    }
    throw std::runtime_error("unterminated varint64 in posting list");
}

inline void skip_varint_u32(const std::uint8_t* data, std::size_t size, std::size_t& offset) {
    for (int i = 0; i < 5; ++i) {
        if (offset >= size) {
            throw std::runtime_error("truncated varint32 while skipping positions");
        }
        const std::uint8_t byte = data[offset++];
        if (i == 4 && (byte & 0xF0u) != 0u) {
            throw std::runtime_error("varint32 overflow while skipping positions");
        }
        if ((byte & 0x80u) == 0u) {
            return;
        }
    }
    throw std::runtime_error("unterminated varint32 while skipping positions");
}

inline void encode_posting_list(std::vector<std::uint8_t>& out, const std::vector<Posting>& list) {
    std::uint32_t prev_doc_id = 0;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Posting& posting = list[i];
        const std::uint32_t doc_delta = (i == 0) ? posting.document_id : (posting.document_id - prev_doc_id);
        prev_doc_id = posting.document_id;
        encode_varint_u32(out, doc_delta);

        const std::size_t pos_count = posting.positions.size();
        if (pos_count > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("posting position count exceeds u32 limit");
        }
        const bool diff_pos = (pos_count != posting.term_frequency);
        const std::uint64_t tf_tagged =
            (static_cast<std::uint64_t>(posting.term_frequency) << 1) | (diff_pos ? 1u : 0u);
        encode_varint_u64(out, tf_tagged);
        if (diff_pos) {
            encode_varint_u32(out, static_cast<std::uint32_t>(pos_count));
        }

        std::uint32_t prev_pos = 0;
        for (std::size_t j = 0; j < pos_count; ++j) {
            const std::uint32_t pos = posting.positions[j];
            const std::uint32_t pos_delta = (j == 0) ? pos : (pos - prev_pos);
            prev_pos = pos;
            encode_varint_u32(out, pos_delta);
        }
    }
}

inline std::vector<LightPosting> decode_posting_list_light(const std::uint8_t* data,
                                                           std::size_t byte_len,
                                                           std::uint32_t df) {
    if (df == 0) {
        if (byte_len != 0) {
            throw std::runtime_error("non-empty bytes for zero-df posting list");
        }
        return {};
    }
    if (df > byte_len / 2) {
        throw std::runtime_error("invalid posting df exceeds compressed byte bounds");
    }

    std::vector<LightPosting> result;
    result.reserve(df);
    std::size_t offset = 0;
    std::uint32_t prev_doc_id = 0;

    for (std::uint32_t i = 0; i < df; ++i) {
        const std::uint32_t doc_delta = decode_varint_u32(data, byte_len, offset);
        if (i > 0 && doc_delta == 0) {
            throw std::runtime_error("non-increasing doc_id delta in posting list");
        }
        if (i > 0 && doc_delta > std::numeric_limits<std::uint32_t>::max() - prev_doc_id) {
            throw std::runtime_error("doc_id overflow in posting list");
        }
        const std::uint32_t doc_id = (i == 0) ? doc_delta : (prev_doc_id + doc_delta);
        prev_doc_id = doc_id;

        const std::uint64_t tf_tagged = decode_varint_u64(data, byte_len, offset);
        const std::uint64_t tf_u64 = tf_tagged >> 1;
        if (tf_u64 > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("term frequency overflow in posting list");
        }
        const auto tf = static_cast<std::uint32_t>(tf_u64);
        const bool diff_pos = (tf_tagged & 1u) != 0u;
        const std::uint32_t pos_count = diff_pos ? decode_varint_u32(data, byte_len, offset) : tf;

        if (pos_count > byte_len - offset) {
            throw std::runtime_error("invalid position count exceeds remaining posting bytes");
        }
        for (std::uint32_t p = 0; p < pos_count; ++p) {
            skip_varint_u32(data, byte_len, offset);
        }
        result.push_back({doc_id, tf});
    }

    if (offset != byte_len) {
        throw std::runtime_error("unexpected trailing bytes in compressed posting list");
    }
    return result;
}

inline std::vector<Posting> decode_posting_list_full(const std::uint8_t* data,
                                                     std::size_t byte_len,
                                                     std::uint32_t df) {
    if (df == 0) {
        if (byte_len != 0) {
            throw std::runtime_error("non-empty bytes for zero-df posting list");
        }
        return {};
    }
    if (df > byte_len / 2) {
        throw std::runtime_error("invalid posting df exceeds compressed byte bounds");
    }

    std::vector<Posting> result;
    result.reserve(df);
    std::size_t offset = 0;
    std::uint32_t prev_doc_id = 0;

    for (std::uint32_t i = 0; i < df; ++i) {
        const std::uint32_t doc_delta = decode_varint_u32(data, byte_len, offset);
        if (i > 0 && doc_delta == 0) {
            throw std::runtime_error("non-increasing doc_id delta in posting list");
        }
        if (i > 0 && doc_delta > std::numeric_limits<std::uint32_t>::max() - prev_doc_id) {
            throw std::runtime_error("doc_id overflow in posting list");
        }
        const std::uint32_t doc_id = (i == 0) ? doc_delta : (prev_doc_id + doc_delta);
        prev_doc_id = doc_id;

        const std::uint64_t tf_tagged = decode_varint_u64(data, byte_len, offset);
        const std::uint64_t tf_u64 = tf_tagged >> 1;
        if (tf_u64 > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("term frequency overflow in posting list");
        }
        const auto tf = static_cast<std::uint32_t>(tf_u64);
        const bool diff_pos = (tf_tagged & 1u) != 0u;
        const std::uint32_t pos_count = diff_pos ? decode_varint_u32(data, byte_len, offset) : tf;

        if (pos_count > byte_len - offset) {
            throw std::runtime_error("invalid position count exceeds remaining posting bytes");
        }

        Posting posting;
        posting.document_id = doc_id;
        posting.term_frequency = tf;
        posting.positions.reserve(pos_count);

        std::uint32_t prev_pos = 0;
        for (std::uint32_t p = 0; p < pos_count; ++p) {
            const std::uint32_t pos_delta = decode_varint_u32(data, byte_len, offset);
            if (p > 0 && pos_delta > std::numeric_limits<std::uint32_t>::max() - prev_pos) {
                throw std::runtime_error("position overflow in posting list");
            }
            const std::uint32_t pos = (p == 0) ? pos_delta : (prev_pos + pos_delta);
            prev_pos = pos;
            posting.positions.push_back(pos);
        }
        result.push_back(std::move(posting));
    }

    if (offset != byte_len) {
        throw std::runtime_error("unexpected trailing bytes in compressed posting list");
    }
    return result;
}

} // namespace doc_finder
