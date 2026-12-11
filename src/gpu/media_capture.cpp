#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/v13_features.h"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

namespace fs = std::filesystem;

namespace noware::v13 {

bool SaveFramebufferScreenshotBmp(const std::wstring& path, const uint32_t* bgra, uint32_t w, uint32_t h,
                                  bool also_copy_clipboard, std::string* err) {
    if (!bgra || w == 0 || h == 0) {
        if (err) *err = "No framebuffer pixels available.";
        return false;
    }

    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);

    uint32_t rowStride = ((w * 3u) + 3u) & ~3u;
    uint32_t imgBytes = rowStride * h;

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42; // 'BM'
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + imgBytes;

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = (LONG)w;
    bih.biHeight = (LONG)h; // bottom-up DIB
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = imgBytes;

    std::vector<uint8_t> dib(imgBytes, 0);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* dst = dib.data() + (size_t)(h - 1 - y) * rowStride;
        const uint32_t* src = bgra + (size_t)y * w;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t px = src[x];
            dst[x * 3 + 0] = (uint8_t)(px & 0xFF);         // B
            dst[x * 3 + 1] = (uint8_t)((px >> 8) & 0xFF);  // G
            dst[x * 3 + 2] = (uint8_t)((px >> 16) & 0xFF); // R
        }
    }

    {
        std::ofstream f{fs::path(path), std::ios::binary};
        if (!f) {
            if (err) *err = "Cannot create screenshot BMP file.";
            return false;
        }
        f.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
        f.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
        f.write(reinterpret_cast<const char*>(dib.data()), dib.size());
    }

    if (also_copy_clipboard && OpenClipboard(nullptr)) {
        EmptyClipboard();
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, sizeof(bih) + dib.size());
        if (hMem) {
            uint8_t* p = static_cast<uint8_t*>(GlobalLock(hMem));
            if (p) {
                std::memcpy(p, &bih, sizeof(bih));
                std::memcpy(p + sizeof(bih), dib.data(), dib.size());
                GlobalUnlock(hMem);
                SetClipboardData(CF_DIB, hMem);
            }
        }
        CloseClipboard();
    }
    return true;
}

// =========================================================================
// Pure-C++ Zero-Dependency RIFF-AVI Uncompressed 24-bit Video Recorder
// Plays natively on Windows XP, 7, 10, 11, and VLC!
// =========================================================================
struct AviRecorder::Impl {
    std::mutex mtx;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps = 15;
    uint32_t row_stride = 0;
    uint32_t frame_bytes = 0;
    uint32_t movi_list_pos = 0;
    std::vector<uint32_t> frame_offsets;
    std::vector<uint8_t> bgr_buf;

    void WriteRaw(const void* data, uint32_t len) {
        DWORD w = 0;
        WriteFile(hFile, data, len, &w, nullptr);
    }
    void WriteU32(uint32_t v) { WriteRaw(&v, 4); }
    void WriteFourCC(const char cc[4]) { WriteRaw(cc, 4); }
    uint32_t Tell() const {
        LARGE_INTEGER zero{}, pos{};
        SetFilePointerEx(hFile, zero, &pos, FILE_CURRENT);
        return (uint32_t)pos.QuadPart;
    }
    void PatchU32(uint32_t offset, uint32_t val) {
        LARGE_INTEGER li{}; li.QuadPart = offset;
        SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN);
        WriteU32(val);
    }
};

AviRecorder::AviRecorder() : impl_(std::make_unique<Impl>()) {}
AviRecorder::~AviRecorder() { Stop(); }

bool AviRecorder::Start(const std::wstring& path, uint32_t width, uint32_t height, uint32_t fps, std::string* err) {
    Stop();
    if (width == 0 || height == 0) { if (err) *err = "Invalid video dimensions."; return false; }
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);

    std::lock_guard<std::mutex> lk(impl_->mtx);
    impl_->hFile = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (impl_->hFile == INVALID_HANDLE_VALUE) {
        if (err) *err = "Failed to create AVI file.";
        return false;
    }

    impl_->width = width;
    impl_->height = height;
    impl_->fps = fps ? fps : 15;
    impl_->row_stride = ((width * 3u) + 3u) & ~3u;
    impl_->frame_bytes = impl_->row_stride * height;
    impl_->frame_offsets.clear();
    impl_->bgr_buf.assign(impl_->frame_bytes, 0);

    // RIFF AVI header skeleton (sizes patched in Stop())
    impl_->WriteFourCC("RIFF"); impl_->WriteU32(0); impl_->WriteFourCC("AVI ");
    impl_->WriteFourCC("LIST"); impl_->WriteU32(192); impl_->WriteFourCC("hdrl");

    // avih (56 bytes)
    impl_->WriteFourCC("avih"); impl_->WriteU32(56);
    uint32_t avih[14]{};
    avih[0] = 1000000u / impl_->fps; // dwMicroSecPerFrame
    avih[1] = impl_->frame_bytes * impl_->fps; // dwMaxBytesPerSec
    avih[3] = 0x10; // AVIF_HASINDEX
    avih[4] = 0;    // dwTotalFrames (patched at offset 48)
    avih[6] = 1;    // dwStreams
    avih[7] = impl_->frame_bytes;
    avih[8] = width;
    avih[9] = height;
    impl_->WriteRaw(avih, sizeof(avih));

    // LIST strl (116 bytes)
    impl_->WriteFourCC("LIST"); impl_->WriteU32(116); impl_->WriteFourCC("strl");

    // strh (56 bytes)
    impl_->WriteFourCC("strh"); impl_->WriteU32(56);
    uint32_t strh[14]{};
    std::memcpy(&strh[0], "vids", 4);
    std::memcpy(&strh[1], "DIB ", 4);
    strh[5] = 1;           // dwScale
    strh[6] = impl_->fps;  // dwRate
    strh[8] = 0;           // dwLength (patched at offset 140)
    strh[9] = impl_->frame_bytes;
    impl_->WriteRaw(strh, sizeof(strh));

    // strf (BITMAPINFOHEADER, 40 bytes)
    impl_->WriteFourCC("strf"); impl_->WriteU32(40);
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(bih);
    bih.biWidth = (LONG)width;
    bih.biHeight = (LONG)height;
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = impl_->frame_bytes;
    impl_->WriteRaw(&bih, sizeof(bih));

    // LIST movi
    impl_->movi_list_pos = impl_->Tell();
    impl_->WriteFourCC("LIST"); impl_->WriteU32(0); impl_->WriteFourCC("movi");

    path_ = path;
    frame_count_ = 0;
    recording_ = true;
    return true;
}

bool AviRecorder::WriteFrameBgra(const uint32_t* bgra, uint32_t width, uint32_t height) {
    if (!recording_ || !bgra) return false;
    std::lock_guard<std::mutex> lk(impl_->mtx);
    if (impl_->hFile == INVALID_HANDLE_VALUE) return false;

    // Nearest-neighbor scale if guest changed resolution mid-recording
    for (uint32_t y = 0; y < impl_->height; ++y) {
        uint32_t sy = (y * height) / impl_->height;
        uint8_t* dst = impl_->bgr_buf.data() + (size_t)(impl_->height - 1 - y) * impl_->row_stride;
        const uint32_t* src = bgra + (size_t)sy * width;
        for (uint32_t x = 0; x < impl_->width; ++x) {
            uint32_t sx = (x * width) / impl_->width;
            uint32_t px = src[sx];
            dst[x * 3 + 0] = (uint8_t)(px & 0xFF);
            dst[x * 3 + 1] = (uint8_t)((px >> 8) & 0xFF);
            dst[x * 3 + 2] = (uint8_t)((px >> 16) & 0xFF);
        }
    }

    uint32_t chunkOff = impl_->Tell() - (impl_->movi_list_pos + 8);
    impl_->frame_offsets.push_back(chunkOff);
    impl_->WriteFourCC("00dc");
    impl_->WriteU32(impl_->frame_bytes);
    impl_->WriteRaw(impl_->bgr_buf.data(), impl_->frame_bytes);
    frame_count_++;
    return true;
}

bool AviRecorder::Stop() {
    if (!recording_) return true;
    std::lock_guard<std::mutex> lk(impl_->mtx);
    recording_ = false;
    if (impl_->hFile == INVALID_HANDLE_VALUE) return true;

    uint32_t moviEnd = impl_->Tell();
    uint32_t moviSize = moviEnd - (impl_->movi_list_pos + 8);

    // Write idx1 index chunk
    impl_->WriteFourCC("idx1");
    impl_->WriteU32((uint32_t)(impl_->frame_offsets.size() * 16));
    for (uint32_t off : impl_->frame_offsets) {
        impl_->WriteFourCC("00dc");
        impl_->WriteU32(0x10); // AVIIF_KEYFRAME
        impl_->WriteU32(off);
        impl_->WriteU32(impl_->frame_bytes);
    }

    uint32_t fileEnd = impl_->Tell();
    impl_->PatchU32(4, fileEnd - 8);                           // RIFF size
    impl_->PatchU32(48, (uint32_t)impl_->frame_offsets.size()); // avih.dwTotalFrames
    impl_->PatchU32(140, (uint32_t)impl_->frame_offsets.size());// strh.dwLength
    impl_->PatchU32(impl_->movi_list_pos + 4, moviSize);       // LIST movi size

    FlushFileBuffers(impl_->hFile);
    CloseHandle(impl_->hFile);
    impl_->hFile = INVALID_HANDLE_VALUE;
    return true;
}

} // namespace noware::v13
