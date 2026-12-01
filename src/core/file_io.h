#pragma once
#include "las_error.h"
#include <cstddef>
#include <cstdint>

namespace HLas::detail {

// Hur en fil öppnas och mappas.
//   Read       — källfilerna. Andra får läsa och radera, inte skriva.
//   SharedRead — cachens läsare. Andra får dessutom skriva, och en skrivning
//                syns i mappningen utan att den öppnas om (MAP_SHARED).
//   Write      — cachens skrivare. Andra får läsa och radera men inte skriva,
//                så en andra skrivare nekas på Windows.
enum class MapMode : uint8_t { Read, SharedRead, Write };

class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    ErrorCode open(const char* path, MapMode mode = MapMode::Read);
    void close();

    const uint8_t* data() const { return data_; }
    // nullptr utom i MapMode::Write.
    uint8_t* writable_data() {
        return mode_ == MapMode::Write ? const_cast<uint8_t*>(data_) : nullptr;
    }
    size_t size() const { return size_; }
    bool is_open() const { return data_ != nullptr; }

    // Är de två öppna mappningarna samma fil på disk? Volym och filindex på
    // Windows, st_dev och st_ino på POSIX. En fil som byggts om och bytt namn
    // in på samma sökväg är en ANNAN fil, även med samma storlek och innehåll.
    bool same_file(const MappedFile& other) const;

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    MapMode mode_ = MapMode::Read;
#ifdef _WIN32
    void* file_handle_ = nullptr;
    void* mapping_handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

} // namespace HLas::detail
