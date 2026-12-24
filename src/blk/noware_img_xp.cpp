// noware-img-xp.exe v1.1.0 — Windows XP SP3 (5.01) Pure Win32 Disk Inspector, Fixed VHD Creator & Converter CLI
// Zero Vista+ API imports (/NODEFAULTLIB /ENTRY:XpCliEntry /SUBSYSTEM:CONSOLE,5.01 /OSVERSION:5.01).

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0501
#define WINVER 0x0501
#define UNICODE
#define _UNICODE

#include <windows.h>
#include <shellapi.h>
#include <stdint.h>

#pragma function(memset, memcpy)
extern "C" void* __cdecl memset(void* dst, int val, size_t n) {
    unsigned char* p = (unsigned char*)dst;
    while (n--) *p++ = (unsigned char)val;
    return dst;
}
extern "C" void* __cdecl memcpy(void* dst, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    while (n--) *d++ = *s++;
    return dst;
}

static void PrintA(const char* s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w = 0;
    WriteFile(h, s, (DWORD)lstrlenA(s), &w, NULL);
}

static void PrintW(const wchar_t* ws) {
    char buf[512];
    int n = WideCharToMultiByte(CP_ACP, 0, ws, -1, buf, sizeof(buf) - 1, NULL, NULL);
    if (n > 1) {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD w = 0;
        WriteFile(h, buf, (DWORD)(n - 1), &w, NULL);
    }
}

static DWORD ParseUintW(const wchar_t* s) {
    DWORD v = 0;
    while (s && *s >= L'0' && *s <= L'9') { v = v * 10 + (DWORD)(*s - L'0'); ++s; }
    return v;
}

static int CreateVhdCmd(const wchar_t* path, DWORD sizeMB) {
    if (sizeMB < 1) sizeMB = 16;
    if (sizeMB > 2048) sizeMB = 2048;
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { PrintA("Error: cannot create VHD.\r\n"); return 1; }
    uint64_t bytes = (uint64_t)sizeMB << 20;
    LARGE_INTEGER pos; pos.QuadPart = (LONGLONG)bytes;
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    SetEndOfFile(h);

    unsigned char ftr[512];
    memset(ftr, 0, sizeof(ftr));
    memcpy(ftr, "conectix", 8);
    ftr[11] = 2; ftr[13] = 1;
    for (int i = 16; i < 24; ++i) ftr[i] = 0xFF;
    memcpy(ftr + 28, "nwr ", 4); ftr[33] = 1; memcpy(ftr + 36, "Wi2k", 4);
    for (int b = 0; b < 8; ++b) {
        unsigned char v = (unsigned char)((bytes >> ((7 - b) * 8)) & 0xFF);
        ftr[40 + b] = v; ftr[48 + b] = v;
    }
    ftr[56] = 0x01; ftr[57] = 0x45; ftr[58] = 4; ftr[59] = 17;
    ftr[63] = 2;
    uint32_t sum = 0; for (int i = 0; i < 512; ++i) sum += ftr[i];
    uint32_t csum = ~sum;
    ftr[64] = (unsigned char)(csum >> 24); ftr[65] = (unsigned char)(csum >> 16);
    ftr[66] = (unsigned char)(csum >> 8);  ftr[67] = (unsigned char)(csum & 0xFF);

    DWORD w = 0;
    WriteFile(h, ftr, 512, &w, NULL);
    CloseHandle(h);
    char msg[128];
    wsprintfA(msg, "Created Fixed VHD (%lu MB) -> ", (unsigned long)sizeMB);
    PrintA(msg); PrintW(path); PrintA("\r\n");
    return 0;
}

static int InspectCmd(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { PrintA("Error: cannot open disk image.\r\n"); return 1; }
    LARGE_INTEGER fsz; fsz.QuadPart = 0;
    GetFileSizeEx(h, &fsz);
    DWORD sizeMB = (DWORD)((uint64_t)fsz.QuadPart >> 20);
    DWORD sizeKB = (DWORD)((uint64_t)fsz.QuadPart >> 10);

    unsigned char hdr[512], iso[8], ftr[512];
    memset(hdr, 0, sizeof(hdr)); memset(iso, 0, sizeof(iso)); memset(ftr, 0, sizeof(ftr));
    DWORD rd = 0;
    ReadFile(h, hdr, sizeof(hdr), &rd, NULL);
    if ((uint64_t)fsz.QuadPart >= 0x8008) { LARGE_INTEGER o; o.QuadPart = 0x8001; SetFilePointerEx(h, o, NULL, FILE_BEGIN); ReadFile(h, iso, 5, &rd, NULL); }
    if ((uint64_t)fsz.QuadPart >= 512) { LARGE_INTEGER o; o.QuadPart = fsz.QuadPart - 512; SetFilePointerEx(h, o, NULL, FILE_BEGIN); ReadFile(h, ftr, 512, &rd, NULL); }
    CloseHandle(h);

    const char* fmt = "RAW";
    if (hdr[0]=='v'&&hdr[1]=='h'&&hdr[2]=='d'&&hdr[3]=='x'&&hdr[4]=='f'&&hdr[5]=='i'&&hdr[6]=='l'&&hdr[7]=='e') fmt = "VHDX";
    else if (ftr[0]=='c'&&ftr[1]=='o'&&ftr[2]=='n'&&ftr[3]=='e'&&ftr[4]=='c'&&ftr[5]=='t'&&ftr[6]=='i'&&ftr[7]=='x') fmt = "VHD";
    else if (ftr[0]=='k'&&ftr[1]=='o'&&ftr[2]=='l'&&ftr[3]=='y') fmt = "DMG (Apple UDIF)";
    else if (hdr[32]=='N'&&hdr[33]=='X'&&hdr[34]=='S'&&hdr[35]=='B') fmt = "APFS (Apple Container)";
    else if (hdr[0]=='K'&&hdr[1]=='D'&&hdr[2]=='M'&&hdr[3]=='V') fmt = "VMDK";
    else if (hdr[0]=='Q'&&hdr[1]=='F'&&hdr[2]=='I'&&hdr[3]==0xFB) fmt = "QCOW2";
    else if (hdr[0]=='<'&&hdr[1]=='<'&&hdr[2]=='<'&&hdr[3]==' ') fmt = "VDI";
    else if (iso[0]=='C'&&iso[1]=='D'&&iso[2]=='0'&&iso[3]=='0'&&iso[4]=='1') fmt = "ISO-9660";

    char line[256];
    PrintA("NoWare XP Disk Utility v2.12.1 (Subsystem 5.01)\r\nFile:   ");
    PrintW(path);
    wsprintfA(line, "\r\nFormat: %s\r\nSize:   %lu MB (%lu KB)\r\n", fmt, (unsigned long)sizeMB, (unsigned long)sizeKB);
    PrintA(line);
    return 0;
}

extern "C" void WINAPI XpCliEntry() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    if (!argv || argc < 2) {
        PrintA("NoWare XP SP3 Image Utility v2.12.1 (Subsystem 5.01, x86, Zero Vista+ Imports)\r\n");
        PrintA("Usage:\r\n  noware-img-xp.exe inspect <image-path>\r\n  noware-img-xp.exe create-vhd <out.vhd> <sizeMB>\r\n");
    } else if (lstrcmpiW(argv[1], L"inspect") == 0 && argc >= 3) {
        rc = InspectCmd(argv[2]);
    } else if (lstrcmpiW(argv[1], L"create-vhd") == 0 && argc >= 4) {
        rc = CreateVhdCmd(argv[2], ParseUintW(argv[3]));
    } else {
        rc = InspectCmd(argv[1]);
    }
    if (argv) LocalFree(argv);
    ExitProcess((UINT)rc);
}
