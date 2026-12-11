#pragma once

#include <cstddef>
#include <filesystem>
#include <span>

namespace patchwright::tools {

/// Read-only memory mapping of a whole file. Large files are paged in by the
/// OS on demand, so diffing and applying do not need them to fit in RAM.
class MappedFile {
public:
    /// Throws std::system_error if the file cannot be opened or mapped.
    explicit MappedFile(const std::filesystem::path& path);
    ~MappedFile();

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return {data_, size_}; }

private:
    void release() noexcept;

    const std::byte* data_ = nullptr;
    std::size_t size_ = 0;
#ifdef _WIN32
    void* file_ = nullptr;
    void* mapping_ = nullptr;
#endif
};

}  // namespace patchwright::tools
