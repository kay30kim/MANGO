// usb_writer.cpp: writes the disk image to a USB disk and accepts it only if the readback matches.
// flash_usb.ps1 builds it (MinGW-w64 g++) and calls it after it has checked and confirmed the disk:
//
//   usb-writer <image> <sha256> <\\?\ device path> <disk number> [<\\?\Volume{...}> ...]
//   usb-writer --file <image> <sha256> <new file>     the same write and readback into a new regular
//                                                      file, for testing without a USB disk
//
// Order: the image must hash to <sha256>; the handle that will be written must answer as removable USB
// storage with that disk number and hold the image; every listed volume must lie on that disk, and is
// locked and dismounted; then the image is written in 1 MiB blocks, flushed, read back and hashed again.
// Prints "Verified USB readback <sha256>" (or "Verified file readback ...") on success; anything else
// exits nonzero with the reason on stderr.
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>

#include <cstdio>
#include <cwchar>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr DWORD kBlock = 1 << 20;
constexpr unsigned long long kSector = 512;

std::string narrow(const std::wstring &w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}

[[noreturn]] void fail(const std::string &what, DWORD error = GetLastError()) {
    char text[512] = "";
    if (error) FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, sizeof text, nullptr);
    std::string message = what;
    if (error) {
        std::string reason = text;
        while (!reason.empty() && (reason.back() == '\n' || reason.back() == '\r' || reason.back() == ' ')) reason.pop_back();
        message += " (error " + std::to_string(error) + ": " + reason + ")";
    }
    throw std::runtime_error(message);
}

class Handle {
  public:
    explicit Handle(HANDLE h = INVALID_HANDLE_VALUE) : h_(h) {}
    Handle(Handle &&o) noexcept : h_(o.h_) { o.h_ = INVALID_HANDLE_VALUE; }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_); }
    HANDLE get() const { return h_; }

  private:
    HANDLE h_;
};

Handle open(const std::wstring &path, DWORD access, DWORD disposition, DWORD flags) {
    HANDLE h = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, disposition, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) fail("cannot open " + narrow(path));
    return Handle(h);
}

class Sha256 {
  public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
            BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0)
            fail("SHA-256 is not available", 0);
    }
    ~Sha256() {
        if (hash_) BCryptDestroyHash(hash_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    void update(const unsigned char *p, DWORD n) {
        if (BCryptHashData(hash_, const_cast<PUCHAR>(p), n, 0) < 0) fail("SHA-256 failed", 0);
    }
    std::string hex() {
        unsigned char digest[32];
        if (BCryptFinishHash(hash_, digest, sizeof digest, 0) < 0) fail("SHA-256 failed", 0);
        static const char *digits = "0123456789abcdef";
        std::string s;
        for (unsigned char b : digest) { s += digits[b >> 4]; s += digits[b & 15]; }
        return s;
    }

  private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

std::string lower(std::string s) {
    for (auto &c : s) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

void ioctl(HANDLE h, DWORD code, void *in, DWORD in_size, void *out, DWORD out_size, DWORD *returned, const std::string &what) {
    DWORD n = 0;
    if (!DeviceIoControl(h, code, in, in_size, out, out_size, &n, nullptr)) fail(what);
    if (returned) *returned = n;
}

// Reads the whole image, returning its size and SHA-256.
std::string hash_image(HANDLE image, unsigned long long &size) {
    std::vector<unsigned char> buf(kBlock);
    Sha256 sha;
    size = 0;
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(image, buf.data(), kBlock, &n, nullptr)) fail("cannot read the image");
        if (n == 0) break;
        sha.update(buf.data(), n);
        size += n;
    }
    return sha.hex();
}

void seek_start(HANDLE h, const char *what) {
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) fail(std::string("cannot seek ") + what);
}

// Copies size bytes of the image to dest, flushes, reads them back and compares the SHA-256.
std::string write_and_verify(HANDLE image, HANDLE dest, unsigned long long size) {
    std::vector<unsigned char> buf(kBlock);
    seek_start(image, "the image");
    for (unsigned long long done = 0; done < size;) {
        DWORD want = DWORD(size - done < kBlock ? size - done : kBlock), n = 0;
        if (!ReadFile(image, buf.data(), want, &n, nullptr)) fail("cannot read the image");
        if (n != want) fail("the image changed size while it was written", 0);
        if (!WriteFile(dest, buf.data(), want, &n, nullptr)) fail("write failed at byte " + std::to_string(done));
        if (n != want) fail("short write at byte " + std::to_string(done), 0);
        done += n;
        if (done == size || done % (64ull << 20) == 0)
            std::printf("written %llu of %llu MiB\n", done >> 20, size >> 20), std::fflush(stdout);
    }
    if (!FlushFileBuffers(dest)) fail("flush failed");
    seek_start(dest, "back to the start");
    Sha256 sha;
    for (unsigned long long done = 0; done < size;) {
        DWORD want = DWORD(size - done < kBlock ? size - done : kBlock), n = 0;
        if (!ReadFile(dest, buf.data(), want, &n, nullptr)) fail("readback failed at byte " + std::to_string(done));
        if (n != want) fail("short read at byte " + std::to_string(done), 0);
        sha.update(buf.data(), n);
        done += n;
    }
    return sha.hex();
}

// The handle that is written must be removable USB storage with the expected disk number.
void check_usb_disk(HANDLE disk, DWORD number, unsigned long long size) {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    std::vector<unsigned char> buf(4096);
    DWORD returned = 0;
    ioctl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, buf.data(), DWORD(buf.size()), &returned,
          "the device does not describe itself as storage");
    auto *d = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buf.data());
    if (returned < offsetof(STORAGE_DEVICE_DESCRIPTOR, RawPropertiesLength) || !d->RemovableMedia || d->BusType != BusTypeUsb)
        fail("the open device is not removable USB storage", 0);
    STORAGE_DEVICE_NUMBER id{};
    ioctl(disk, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &id, sizeof id, nullptr, "cannot read the disk number");
    if (id.DeviceType != FILE_DEVICE_DISK || id.DeviceNumber != number)
        fail("disk identity mismatch: the path is disk " + std::to_string(id.DeviceNumber) + ", not " + std::to_string(number), 0);
    GET_LENGTH_INFORMATION length{};
    ioctl(disk, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &length, sizeof length, nullptr, "cannot read the disk size");
    if ((unsigned long long)length.Length.QuadPart < size) fail("the image is larger than the disk", 0);
}

// Every extent of the volume must lie on the disk being written; then it is locked and dismounted.
Handle lock_volume(const std::wstring &path, DWORD number) {
    Handle volume = open(path, GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING, FILE_FLAG_WRITE_THROUGH);
    std::vector<unsigned char> buf(sizeof(VOLUME_DISK_EXTENTS) + 32 * sizeof(DISK_EXTENT));
    ioctl(volume.get(), IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(), DWORD(buf.size()), nullptr,
          "cannot read the disk extents of " + narrow(path));
    auto *extents = reinterpret_cast<const VOLUME_DISK_EXTENTS *>(buf.data());
    if (extents->NumberOfDiskExtents == 0) fail(narrow(path) + " has no disk extents", 0);
    for (DWORD i = 0; i < extents->NumberOfDiskExtents; ++i)
        if (extents->Extents[i].DiskNumber != number) fail(narrow(path) + " is not on disk " + std::to_string(number), 0);
    ioctl(volume.get(), FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, nullptr, "cannot lock " + narrow(path));
    ioctl(volume.get(), FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, nullptr, "cannot dismount " + narrow(path));
    return volume;
}

int usage() {
    std::fprintf(stderr, "usage: usb-writer <image> <sha256> <\\\\?\\ device path> <disk number> [<\\\\?\\Volume{...}> ...]\n"
                         "       usb-writer --file <image> <sha256> <new file>\n");
    return 2;
}

int run(int argc, wchar_t **argv) {
    bool to_file = argc >= 2 && std::wcscmp(argv[1], L"--file") == 0;
    if (to_file ? argc != 5 : argc < 5) return usage();
    int a = to_file ? 2 : 1;
    std::wstring image_path = argv[a], target = argv[a + 2];
    std::string expected = lower(narrow(argv[a + 1]));
    if (expected.size() != 64 || expected.find_first_not_of("0123456789abcdef") != std::string::npos) return usage();

    Handle image = open(image_path, GENERIC_READ, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN);
    unsigned long long size = 0;
    if (hash_image(image.get(), size) != expected) fail("the image does not match its SHA-256", 0);
    if (size == 0 || size % kSector) fail("the image size is not a whole number of 512-byte sectors", 0);

    std::string got;
    if (to_file) {
        // Only an ordinary new file: never a device, pipe or network path, never an existing file.
        if (target.size() < 3 || target.compare(0, 2, L"\\\\") == 0 || target.compare(0, 2, L"//") == 0 || target[1] != L':')
            fail("--file needs a new file on a local drive, such as C:\\temp\\copy.img", 0);
        Handle dest = open(target, GENERIC_READ | GENERIC_WRITE, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH);
        if (GetFileType(dest.get()) != FILE_TYPE_DISK) fail("--file target is not a regular file", 0);
        got = write_and_verify(image.get(), dest.get(), size);
        if (got != expected) fail("file readback SHA-256 mismatch: " + got, 0);
        std::printf("Verified file readback %s\n", got.c_str());
        return 0;
    }

    if (target.compare(0, 4, L"\\\\?\\") != 0) fail("the device must be a \\\\?\\ device interface path", 0);
    wchar_t *end = nullptr;
    unsigned long number = std::wcstoul(argv[4], &end, 10);
    if (!end || *end || end == argv[4]) return usage();
    Handle disk = open(target, GENERIC_READ | GENERIC_WRITE, OPEN_EXISTING, FILE_FLAG_WRITE_THROUGH);
    check_usb_disk(disk.get(), DWORD(number), size);
    std::vector<Handle> locked;  // kept open: the volumes stay locked until the write is verified
    for (int i = 5; i < argc; ++i) locked.push_back(lock_volume(argv[i], DWORD(number)));
    got = write_and_verify(image.get(), disk.get(), size);
    if (got != expected) fail("USB readback SHA-256 mismatch: " + got, 0);
    std::printf("Verified USB readback %s\n", got.c_str());
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "usb-writer: %s\n", e.what());
        return 1;
    }
}
