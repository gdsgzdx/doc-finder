#include "doc_finder/mapped_file.hpp"

#include "doc_finder/document.hpp"

#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace doc_finder {

MappedFile::~MappedFile() noexcept {
    close();
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(other.data_),
      size_(other.size_),
      is_open_(other.is_open_),
      path_(std::move(other.path_)),
#ifdef _WIN32
      file_handle_(other.file_handle_),
      mapping_handle_(other.mapping_handle_)
#else
      fd_(other.fd_)
#endif
{
    other.data_ = nullptr;
    other.size_ = 0;
    other.is_open_ = false;
#ifdef _WIN32
    other.file_handle_ = nullptr;
    other.mapping_handle_ = nullptr;
#else
    other.fd_ = -1;
#endif
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        close();
        data_ = other.data_;
        size_ = other.size_;
        is_open_ = other.is_open_;
        path_ = std::move(other.path_);
#ifdef _WIN32
        file_handle_ = other.file_handle_;
        mapping_handle_ = other.mapping_handle_;
        other.file_handle_ = nullptr;
        other.mapping_handle_ = nullptr;
#else
        fd_ = other.fd_;
        other.fd_ = -1;
#endif
        other.data_ = nullptr;
        other.size_ = 0;
        other.is_open_ = false;
    }
    return *this;
}

void MappedFile::close() noexcept {
#ifdef _WIN32
    if (data_ != nullptr) {
        ::UnmapViewOfFile(static_cast<LPCVOID>(data_));
        data_ = nullptr;
    }
    if (mapping_handle_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(mapping_handle_));
        mapping_handle_ = nullptr;
    }
    if (file_handle_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(file_handle_));
        file_handle_ = nullptr;
    }
#else
    if (data_ != nullptr && size_ > 0) {
        ::munmap(const_cast<std::uint8_t*>(data_), size_);
        data_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
    size_ = 0;
    is_open_ = false;
    path_.clear();
}

MappedFile MappedFile::open(const std::filesystem::path& path) {
    MappedFile mapped;
    mapped.path_ = path;

#ifdef _WIN32
    const HANDLE file = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("index does not exist or cannot be opened: " + path_to_utf8(path));
    }
    mapped.file_handle_ = static_cast<void*>(file);

    LARGE_INTEGER file_size{};
    if (!::GetFileSizeEx(file, &file_size) || file_size.QuadPart < 0) {
        mapped.close();
        throw std::runtime_error("cannot determine index file size: " + path_to_utf8(path));
    }
    const auto u64_size = static_cast<std::uint64_t>(file_size.QuadPart);
    if (u64_size > std::numeric_limits<std::size_t>::max()) {
        mapped.close();
        throw std::runtime_error("index file is too large to map: " + path_to_utf8(path));
    }
    mapped.size_ = static_cast<std::size_t>(u64_size);
    if (mapped.size_ == 0) {
        mapped.is_open_ = true;
        return mapped;
    }

    const HANDLE mapping = ::CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (mapping == nullptr) {
        mapped.close();
        throw std::runtime_error("cannot create file mapping: " + path_to_utf8(path));
    }
    mapped.mapping_handle_ = static_cast<void*>(mapping);

    void* view = ::MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (view == nullptr) {
        mapped.close();
        throw std::runtime_error("cannot map index file view: " + path_to_utf8(path));
    }
    mapped.data_ = static_cast<const std::uint8_t*>(view);
    mapped.is_open_ = true;
    return mapped;
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        throw std::runtime_error("index does not exist or cannot be opened: " + path_to_utf8(path));
    }
    mapped.fd_ = fd;

    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size < 0) {
        mapped.close();
        throw std::runtime_error("cannot determine index file size: " + path_to_utf8(path));
    }
    const auto u64_size = static_cast<std::uint64_t>(st.st_size);
    if (u64_size > std::numeric_limits<std::size_t>::max()) {
        mapped.close();
        throw std::runtime_error("index file is too large to map: " + path_to_utf8(path));
    }
    mapped.size_ = static_cast<std::size_t>(u64_size);
    if (mapped.size_ == 0) {
        mapped.is_open_ = true;
        return mapped;
    }

    void* view = ::mmap(nullptr, mapped.size_, PROT_READ, MAP_PRIVATE, fd, 0);
    if (view == MAP_FAILED) {
        mapped.close();
        throw std::runtime_error("cannot mmap index file: " + path_to_utf8(path));
    }
    mapped.data_ = static_cast<const std::uint8_t*>(view);
    mapped.is_open_ = true;
    return mapped;
#endif
}

} // namespace doc_finder
