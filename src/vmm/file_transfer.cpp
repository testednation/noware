#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/features.h"
#include <algorithm>

namespace noware::features {

namespace {

std::wstring BaseName(const std::wstring& p) {
    std::wstring s = p;
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    size_t sl = s.find_last_of(L"\\/");
    return (sl == std::wstring::npos) ? s : s.substr(sl + 1);
}

bool CopyRecursive(const std::wstring& src, const std::wstring& dst,
                   uint64_t& files, uint64_t& bytes, std::string* err)
{
    DWORD attr = GetFileAttributesW(src.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (err) *err = "Source path does not exist";
        return false;
    }

    if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            if (err) *err = "CopyFileW failed (Win32 error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &fad)) {
            bytes += ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        }
        files++;
        return true;
    }

    CreateDirectoryW(dst.c_str(), nullptr);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((src + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring csrc = src + L"\\" + fd.cFileName;
        std::wstring cdst = dst + L"\\" + fd.cFileName;
        if (!CopyRecursive(csrc, cdst, files, bytes, err)) {
            FindClose(h);
            return false;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return true;
}

} // namespace

std::wstring GetVmShareDir(const std::wstring& vm_id) {
    wchar_t docs[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", docs, MAX_PATH);
    std::wstring root = (n > 0 && n < MAX_PATH)
        ? (std::wstring(docs) + L"\\Documents\\NoWareShare")
        : L"C:\\NoWareShare";
    CreateDirectoryW(root.c_str(), nullptr);
    std::wstring clean_id = vm_id.empty() ? L"default" : vm_id;
    for (wchar_t& c : clean_id) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"') c = L'_';
    }
    std::wstring dir = root + L"\\" + clean_id;
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

bool TransferToVmShare(const std::wstring& vm_id, const std::wstring& src_path,
                       uint64_t* out_files, uint64_t* out_bytes, std::string* err)
{
    std::wstring share = GetVmShareDir(vm_id);
    std::wstring name = BaseName(src_path);
    if (name.empty()) {
        if (err) *err = "Invalid source filename";
        return false;
    }
    std::wstring dst = share + L"\\" + name;
    uint64_t files = 0, bytes = 0;
    if (!CopyRecursive(src_path, dst, files, bytes, err)) return false;
    if (out_files) *out_files = files;
    if (out_bytes) *out_bytes = bytes;
    return true;
}

std::vector<SharedFileItem> ListVmShareItems(const std::wstring& vm_id) {
    std::vector<SharedFileItem> items;
    std::wstring dir = GetVmShareDir(vm_id);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return items;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        SharedFileItem it{};
        it.name = fd.cFileName;
        it.full_path = dir + L"\\" + fd.cFileName;
        it.is_directory = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        it.size_bytes = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        items.push_back(std::move(it));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(items.begin(), items.end(), [](const SharedFileItem& a, const SharedFileItem& b) {
        if (a.is_directory != b.is_directory) return a.is_directory > b.is_directory;
        return a.name < b.name;
    });
    return items;
}

} // namespace noware::features
