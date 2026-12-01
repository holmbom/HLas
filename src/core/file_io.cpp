#include "file_io.h"

#ifdef _WIN32
#include "path_utf8.h"
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace HLas::detail {

MappedFile::~MappedFile() {
    close();
}

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(other.data_)
    , size_(other.size_)
    , mode_(other.mode_)
#ifdef _WIN32
    , file_handle_(other.file_handle_)
    , mapping_handle_(other.mapping_handle_)
#else
    , fd_(other.fd_)
#endif
{
    other.data_ = nullptr;
    other.size_ = 0;
    other.mode_ = MapMode::Read;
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
        mode_ = other.mode_;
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
        other.mode_ = MapMode::Read;
    }
    return *this;
}

#ifdef _WIN32

ErrorCode MappedFile::open(const char* path, MapMode mode) {
    close();

    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty())
        return ErrorCode::FileNotFound;   // ogiltig UTF-8

    const bool write = (mode == MapMode::Write);

    // Delningsläget avgör vem som får ha filen öppen samtidigt.
    //
    // ⚠️ FILE_SHARE_WRITE finns BARA i SharedRead, cachens läsare. Utan den
    // nekas skrivaren medan någon läser cachen, och omvänt nekas en läsare
    // medan skrivaren har den öppen — men en omklassning ska kunna göras medan
    // cachen är öppen, och alla läsare ska se den direkt. Källfilerna (Read)
    // delar inte skrivning, och skrivaren (Write) gör det inte heller, så en
    // andra skrivare nekas med ERROR_SHARING_VIOLATION.
    DWORD share = FILE_SHARE_READ | FILE_SHARE_DELETE;
    if (mode == MapMode::SharedRead) share |= FILE_SHARE_WRITE;

    file_handle_ = CreateFileW(
        wpath.c_str(),
        write ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ,
        // ⛔ FILE_SHARE_DELETE hör hit, och det är inte en detalj. Utan den
        // vägrar Windows radera eller byta namn på en fil så länge vi har den
        // mappad, medan POSIX tillåter det och låter mappningen leva vidare på
        // det gamla innehållet. Två följder av att sakna den:
        //   - BuildSidecar() misslyckades med FileOpenFailed om NÅGON hade den
        //     gamla .hlz-filen öppen, eftersom MoveFileExW inte fick ersätta
        //     den. På Linux lyckas samma anrop.
        //   - Testerna kunde inte städa efter sig; filerna låg kvar i TEMP.
        // Med flaggan beter sig de två plattformarna lika: raderingen går
        // igenom, och vår mappning fortsätter läsa de byte den redan pekar på
        // tills läsaren stängs.
        share,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );

    if (file_handle_ == INVALID_HANDLE_VALUE) {
        file_handle_ = nullptr;
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            return ErrorCode::FileNotFound;
        return ErrorCode::FileOpenFailed;
    }

    LARGE_INTEGER file_size;
    if (!GetFileSizeEx(file_handle_, &file_size)) {
        close();
        return ErrorCode::FileOpenFailed;
    }
    size_ = static_cast<size_t>(file_size.QuadPart);

    if (size_ == 0) {
        close();
        return ErrorCode::FileOpenFailed;
    }

    // Vyer av samma lokala fil hålls överens av Windows, också mellan olika
    // mappningsobjekt och processer — en läsare ser därför skrivarens byte
    // utan att öppnas om.
    mapping_handle_ = CreateFileMappingW(
        file_handle_,
        nullptr,
        write ? PAGE_READWRITE : PAGE_READONLY,
        0, 0,
        nullptr
    );

    if (!mapping_handle_) {
        close();
        return ErrorCode::MmapFailed;
    }

    data_ = static_cast<const uint8_t*>(
        MapViewOfFile(mapping_handle_, write ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, 0)
    );

    if (!data_) {
        close();
        return ErrorCode::MmapFailed;
    }

    mode_ = mode;
    return ErrorCode::Ok;
}

void MappedFile::close() {
    if (data_) {
        UnmapViewOfFile(data_);
        data_ = nullptr;
    }
    if (mapping_handle_) {
        CloseHandle(mapping_handle_);
        mapping_handle_ = nullptr;
    }
    if (file_handle_) {
        CloseHandle(file_handle_);
        file_handle_ = nullptr;
    }
    size_ = 0;
    mode_ = MapMode::Read;
}

bool MappedFile::same_file(const MappedFile& other) const {
    if (!file_handle_ || !other.file_handle_) return false;
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    if (!GetFileInformationByHandle(file_handle_, &a) ||
        !GetFileInformationByHandle(other.file_handle_, &b))
        return false;
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
           a.nFileIndexHigh == b.nFileIndexHigh &&
           a.nFileIndexLow == b.nFileIndexLow;
}

#else // Linux / macOS

ErrorCode MappedFile::open(const char* path, MapMode mode) {
    close();

    const bool write = (mode == MapMode::Write);
    fd_ = ::open(path, write ? O_RDWR : O_RDONLY);
    if (fd_ < 0) {
        if (errno == ENOENT)
            return ErrorCode::FileNotFound;
        return ErrorCode::FileOpenFailed;
    }

    struct stat st;
    if (fstat(fd_, &st) != 0) {
        close();
        return ErrorCode::FileOpenFailed;
    }
    size_ = static_cast<size_t>(st.st_size);

    if (size_ == 0) {
        close();
        return ErrorCode::FileOpenFailed;
    }

    // MAP_SHARED för cachens läsare och skrivare: då är det sidcachens sidor
    // båda ser, och en skrivning syns i läsarens mappning utan att den öppnas
    // om. Med MAP_PRIVATE lovar POSIX inte det (Linux visar ändringen i sidor
    // läsaren inte själv skrivit, men det är inget löfte). POSIX har inget
    // delningsläge, så en andra skrivare nekas inte här.
    const int prot  = write ? (PROT_READ | PROT_WRITE) : PROT_READ;
    const int flags = (mode == MapMode::Read) ? MAP_PRIVATE : MAP_SHARED;
    void* ptr = mmap(nullptr, size_, prot, flags, fd_, 0);
    if (ptr == MAP_FAILED) {
        close();
        return ErrorCode::MmapFailed;
    }
    data_ = static_cast<const uint8_t*>(ptr);

    // Skrivaren hoppar mellan enskilda punkter; sekventiell förläsning vore fel
    // ledtråd där.
    if (!write)
        madvise(const_cast<uint8_t*>(data_), size_, MADV_SEQUENTIAL);

    mode_ = mode;
    return ErrorCode::Ok;
}

void MappedFile::close() {
    if (data_) {
        munmap(const_cast<uint8_t*>(data_), size_);
        data_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    size_ = 0;
    mode_ = MapMode::Read;
}

bool MappedFile::same_file(const MappedFile& other) const {
    if (fd_ < 0 || other.fd_ < 0) return false;
    struct stat a, b;
    if (fstat(fd_, &a) != 0 || fstat(other.fd_, &b) != 0) return false;
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

#endif

} // namespace HLas::detail
