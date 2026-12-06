#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace doc_finder {

// Cross-platform zero-dependency RAII read-only memory-mapped file.
// Uses CreateFileMappingW + MapViewOfFile on Windows and mmap(2) on POSIX.
class MappedFile {
public:
    MappedFile() noexcept = default;
    ~MappedFile() noexcept;

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    static MappedFile open(const std::filesystem::path& path);

    void close() noexcept;

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool is_open() const noexcept { return is_open_; }
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    const std::uint8_t* data_{nullptr};
    std::size_t size_{0};
    bool is_open_{false};
    std::filesystem::path path_;

#ifdef _WIN32
    void* file_handle_{nullptr};
    void* mapping_handle_{nullptr};
#else
    int fd_{-1};
#endif
};

} // namespace doc_finder
