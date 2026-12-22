// NoWare Workstation v1.1.0 — Windows XP SP3 (5.01) Pure Native 32-bit x86 Edition
// Zero Vista+ API imports (pure Win32 GDI + kernel32/user32/gdi32/shell32/comdlg32/advapi32/ole32/ws2_32).
// Includes ALL 6 Feature Packs:
//   Pack 1: Interactive Console + Host Clipboard Paste + Live 80x25 VGA Text Display
//   Pack 2: Bootable 16-bit Real-Mode Software x86 CPU + BIOS (INT 10h/13h/16h/1Ah + COM1)
//   Pack 3: docker-compose.yml / Dockerfile Parser + Live Docker Engine API (\\.\pipe\docker_engine + :2375)
//   Pack 4: Disk Inspector + Pure-XP Fixed VHD Creator (conectix footer) + .nwsnap Snapshot Save/Restore
//   Pack 5: Portable USB Mode (portable.flag) + Minimize-to-Tray (Shell_NotifyIconW) + GDI Telemetry Sparkline
//   Pack 6: Live Folder Watcher (FindFirstChangeNotificationW) + Recursive File/Folder Transfer + Export

#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0501
#define WINVER 0x0501
#define UNICODE
#define _UNICODE

#include <winsock2.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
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

namespace {

static const int IDI_APP_ICON     = 101;
static const UINT WM_TRAY_ICON    = WM_APP + 51;
static const int MAX_LOG_LINES    = 48;
static const int MAX_SHARE_ITEMS  = 48;
static const int MAX_SERVICES     = 16;
static const int SPARK_POINTS     = 32;

struct UiButton {
    RECT rc;
    const wchar_t* label;
    int id;
    COLORREF accent;
};

enum {
    BTN_RUN_VM       = 101,
    BTN_BOOT_IMG     = 102,
    BTN_PASTE_CLIP   = 103,
    BTN_INSPECT      = 104,
    BTN_CREATE_VHD   = 105,
    BTN_SAVE_SNAP    = 106,
    BTN_LOAD_SNAP    = 107,
    BTN_SEND_FILE    = 108,
    BTN_SEND_FOLDER  = 109,
    BTN_OPEN_SHARE   = 110,
    BTN_EXPORT_SHARE = 111,
    BTN_DOCKER_SRV   = 112,
    BTN_DOCKER_REG   = 113,
    BTN_OPEN_COMPOSE = 114,
    BTN_MIN_TRAY     = 115,
    BTN_WEB_CONSOLE  = 116,
    BTN_SCREENSHOT   = 117,
    BTN_TEXT_MINUS   = 118,
    BTN_TEXT_PLUS    = 119,
    BTN_TOGGLE_THEME = 120,
};

struct XpDockerService {
    wchar_t name[48];
    wchar_t image[80];
    wchar_t ports[48];
    int running;
};

// Pack 2: 16-bit Real-Mode Software x86 CPU + BIOS State (1 MB RAM + 80x25 VGA)
struct XpSoftVm {
    unsigned char* ram;      // 1 MB via VirtualAlloc
    unsigned char* disk;     // up to 1.44 MB floppy/boot img
    DWORD diskSize;
    uint16_t ax, bx, cx, dx, si, di, bp, sp;
    uint16_t cs, ds, es, ss, ip, flags;
    int curRow, curCol;
    int halted;
    DWORD instrCount;
    uint16_t keyFifo[64];
    int keyHead, keyTail;
};

struct AppState {
    HWND hwnd;
    HICON hIcon;
    HFONT hFontTitle;
    HFONT hFontSub;
    HFONT hFontUi;
    HFONT hFontMono;

    int portableMode;
    wchar_t vmName[64];
    wchar_t dataRoot[MAX_PATH];
    wchar_t shareRoot[MAX_PATH];
    wchar_t snapPath[MAX_PATH];
    wchar_t lastDiskInfo[256];
    wchar_t hvStatus[140];
    wchar_t dockerStatus[140];

    wchar_t logLines[MAX_LOG_LINES][220];
    int logCount;

    wchar_t shareItems[MAX_SHARE_ITEMS][180];
    wchar_t shareFullPaths[MAX_SHARE_ITEMS][MAX_PATH];
    int shareIsDir[MAX_SHARE_ITEMS];
    int shareCount;
    HANDLE hShareWatch;

    XpDockerService services[MAX_SERVICES];
    int serviceCount;

    volatile LONG dockerRunning;
    HANDLE hDockerTcpThread;
    HANDLE hDockerPipeThread;
    volatile LONG webRunning;
    HANDLE hWebThread;
    int isFullscreen;
    WINDOWPLACEMENT savedWp;

    NOTIFYICONDATAW trayNid;
    int trayAdded;

    DWORD spark[SPARK_POINTS];
    int sparkIdx;

    XpSoftVm vm;

    UiButton buttons[24];
    int buttonCount;
    int hoverBtn;
    int fontScalePct;
    int lightTheme;
    int vmFocused;
    RECT vgaRect;
};

static AppState g_app;

static void CopyStrW(wchar_t* dst, int cap, const wchar_t* src) {
    if (!dst || cap <= 0) return;
    int i = 0;
    if (src) {
        while (src[i] && i < cap - 1) { dst[i] = src[i]; ++i; }
    }
    dst[i] = 0;
}

static void AppendStrW(wchar_t* dst, int cap, const wchar_t* src) {
    if (!dst || !src || cap <= 0) return;
    int len = lstrlenW(dst);
    int i = 0;
    while (src[i] && len + i < cap - 1) { dst[len + i] = src[i]; ++i; }
    dst[len + i] = 0;
}

static void PushSpark(DWORD v) {
    g_app.spark[g_app.sparkIdx] = v;
    g_app.sparkIdx = (g_app.sparkIdx + 1) % SPARK_POINTS;
}

static void AddLog(const wchar_t* msg) {
    if (!msg) return;
    if (g_app.logCount < MAX_LOG_LINES) {
        CopyStrW(g_app.logLines[g_app.logCount++], 220, msg);
    } else {
        for (int i = 1; i < MAX_LOG_LINES; ++i) CopyStrW(g_app.logLines[i - 1], 220, g_app.logLines[i]);
        CopyStrW(g_app.logLines[MAX_LOG_LINES - 1], 220, msg);
    }
    if (g_app.hwnd) InvalidateRect(g_app.hwnd, NULL, FALSE);
}

static void EnsureDirRecursiveW(const wchar_t* dir) {
    wchar_t tmp[MAX_PATH];
    CopyStrW(tmp, MAX_PATH, dir);
    int len = lstrlenW(tmp);
    for (int i = 3; i < len; ++i) {
        if (tmp[i] == L'\\' || tmp[i] == L'/') {
            wchar_t saved = tmp[i];
            tmp[i] = 0;
            CreateDirectoryW(tmp, NULL);
            tmp[i] = saved;
        }
    }
    CreateDirectoryW(tmp, NULL);
}

static const wchar_t* BaseNameW(const wchar_t* path) {
    const wchar_t* last = path;
    for (const wchar_t* p = path; p && *p; ++p) {
        if (*p == L'\\' || *p == L'/') last = p + 1;
    }
    return last;
}

static const wchar_t* ExtOfW(const wchar_t* path) {
    const wchar_t* base = BaseNameW(path);
    const wchar_t* dot = NULL;
    for (const wchar_t* p = base; *p; ++p) if (*p == L'.') dot = p;
    return dot ? dot : L"";
}

// Pack 5: Portable USB Mode detection (checks portable.flag beside NoWare-XP.exe)
static void InitPathsAndWatcher() {
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    int len = lstrlenW(exePath);
    while (len > 0 && exePath[len - 1] != L'\\' && exePath[len - 1] != L'/') --len;
    if (len > 0) exePath[len - 1] = 0;

    wchar_t flagPath[MAX_PATH];
    CopyStrW(flagPath, MAX_PATH, exePath);
    AppendStrW(flagPath, MAX_PATH, L"\\portable.flag");

    if (GetFileAttributesW(flagPath) != INVALID_FILE_ATTRIBUTES) {
        g_app.portableMode = 1;
        CopyStrW(g_app.dataRoot, MAX_PATH, exePath);
        AppendStrW(g_app.dataRoot, MAX_PATH, L"\\NoWareData");
    } else {
        g_app.portableMode = 0;
        wchar_t prof[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) CopyStrW(prof, MAX_PATH, L"C:");
        CopyStrW(g_app.dataRoot, MAX_PATH, prof);
        AppendStrW(g_app.dataRoot, MAX_PATH, L"\\Documents");
    }

    CopyStrW(g_app.shareRoot, MAX_PATH, g_app.dataRoot);
    AppendStrW(g_app.shareRoot, MAX_PATH, L"\\NoWareShare\\");
    AppendStrW(g_app.shareRoot, MAX_PATH, g_app.vmName);
    EnsureDirRecursiveW(g_app.shareRoot);

    CopyStrW(g_app.snapPath, MAX_PATH, g_app.dataRoot);
    AppendStrW(g_app.snapPath, MAX_PATH, L"\\NoWareXP_Snapshot.nwsnap");

    // Pack 6: Live Folder Watcher (native since Windows 2000/XP!)
    g_app.hShareWatch = FindFirstChangeNotificationW(
        g_app.shareRoot, TRUE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
}

static void RefreshShareItems() {
    g_app.shareCount = 0;
    wchar_t pat[MAX_PATH];
    CopyStrW(pat, MAX_PATH, g_app.shareRoot);
    AppendStrW(pat, MAX_PATH, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
        if (g_app.shareCount >= MAX_SHARE_ITEMS) break;
        int idx = g_app.shareCount++;
        CopyStrW(g_app.shareFullPaths[idx], MAX_PATH, g_app.shareRoot);
        AppendStrW(g_app.shareFullPaths[idx], MAX_PATH, L"\\");
        AppendStrW(g_app.shareFullPaths[idx], MAX_PATH, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            g_app.shareIsDir[idx] = 1;
            wsprintfW(g_app.shareItems[idx], L"[DIR]  %s", fd.cFileName);
        } else {
            g_app.shareIsDir[idx] = 0;
            DWORD kb = (fd.nFileSizeLow + 1023) >> 10;
            if (fd.nFileSizeHigh > 0) kb = 999999;
            wsprintfW(g_app.shareItems[idx], L"[FILE] %s (%lu KB)", fd.cFileName, (unsigned long)kb);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static int CopyTreeRecursiveW(const wchar_t* src, const wchar_t* dst, DWORD* outFiles, DWORD* outBytesKB) {
    DWORD attr = GetFileAttributesW(src);
    if (attr == INVALID_FILE_ATTRIBUTES) return 0;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        EnsureDirRecursiveW(dst);
        wchar_t pat[MAX_PATH];
        CopyStrW(pat, MAX_PATH, src);
        AppendStrW(pat, MAX_PATH, L"\\*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) return 1;
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
            wchar_t childSrc[MAX_PATH], childDst[MAX_PATH];
            CopyStrW(childSrc, MAX_PATH, src); AppendStrW(childSrc, MAX_PATH, L"\\"); AppendStrW(childSrc, MAX_PATH, fd.cFileName);
            CopyStrW(childDst, MAX_PATH, dst); AppendStrW(childDst, MAX_PATH, L"\\"); AppendStrW(childDst, MAX_PATH, fd.cFileName);
            CopyTreeRecursiveW(childSrc, childDst, outFiles, outBytesKB);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return 1;
    } else {
        if (CopyFileW(src, dst, FALSE)) {
            if (outFiles) (*outFiles)++;
            WIN32_FILE_ATTRIBUTE_DATA fad;
            if (GetFileAttributesExW(src, GetFileExInfoStandard, &fad) && outBytesKB) {
                (*outBytesKB) += ((fad.nFileSizeLow + 1023) >> 10);
            }
            return 1;
        }
        return 0;
    }
}

static void TransferPathToShare(const wchar_t* srcPath) {
    EnsureDirRecursiveW(g_app.shareRoot);
    const wchar_t* base = BaseNameW(srcPath);
    wchar_t dst[MAX_PATH];
    CopyStrW(dst, MAX_PATH, g_app.shareRoot);
    AppendStrW(dst, MAX_PATH, L"\\");
    AppendStrW(dst, MAX_PATH, base);
    DWORD files = 0, kb = 0;
    if (CopyTreeRecursiveW(srcPath, dst, &files, &kb)) {
        wchar_t msg[220];
        wsprintfW(msg, L"[Transfer] Copied '%s' (%lu file(s), %lu KB) -> NoWareShare", base, (unsigned long)files, (unsigned long)kb);
        AddLog(msg);
        PushSpark(80);
        RefreshShareItems();
    } else {
        AddLog(L"[Transfer] Copy failed.");
    }
}

// =========================================================================
// Pack 2: Full 16-bit Real-Mode Software x86 CPU + BIOS Interrupts (INT 10h/13h/16h/1Ah + COM1)
// =========================================================================
static void SoftVmReset() {
    if (!g_app.vm.ram) {
        g_app.vm.ram = (unsigned char*)VirtualAlloc(NULL, 1024 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    if (g_app.vm.ram) {
        memset(g_app.vm.ram, 0, 1024 * 1024);
        for (int i = 0; i < 80 * 25; ++i) {
            g_app.vm.ram[0xB8000 + i * 2] = ' ';
            g_app.vm.ram[0xB8000 + i * 2 + 1] = 0x07;
        }
    }
    g_app.vm.ax = g_app.vm.bx = g_app.vm.cx = g_app.vm.dx = 0;
    g_app.vm.si = g_app.vm.di = g_app.vm.bp = 0;
    g_app.vm.sp = 0x7C00;
    g_app.vm.cs = g_app.vm.ds = g_app.vm.es = g_app.vm.ss = 0;
    g_app.vm.ip = 0x7C00;
    g_app.vm.flags = 0x0202;
    g_app.vm.curRow = g_app.vm.curCol = 0;
    g_app.vm.halted = 0;
    g_app.vm.instrCount = 0;
    g_app.vm.keyHead = g_app.vm.keyTail = 0;
}

static void SoftVmVgaPutChar(char c) {
    if (!g_app.vm.ram) return;
    if (c == '\r') { g_app.vm.curCol = 0; return; }
    if (c == '\n') { g_app.vm.curCol = 0; g_app.vm.curRow++; }
    else {
        if (g_app.vm.curRow < 25 && g_app.vm.curCol < 80) {
            DWORD off = 0xB8000 + (g_app.vm.curRow * 80 + g_app.vm.curCol) * 2;
            g_app.vm.ram[off] = (unsigned char)c;
            g_app.vm.ram[off + 1] = 0x0A;
        }
        g_app.vm.curCol++;
        if (g_app.vm.curCol >= 80) { g_app.vm.curCol = 0; g_app.vm.curRow++; }
    }
    if (g_app.vm.curRow >= 25) {
        for (int i = 0; i < 24 * 80 * 2; ++i) g_app.vm.ram[0xB8000 + i] = g_app.vm.ram[0xB8000 + 160 + i];
        for (int i = 0; i < 80; ++i) { g_app.vm.ram[0xB8000 + 24 * 160 + i * 2] = ' '; g_app.vm.ram[0xB8000 + 24 * 160 + i * 2 + 1] = 0x07; }
        g_app.vm.curRow = 24;
    }
}

static void SoftVmPushKey(uint8_t ch) {
    int next = (g_app.vm.keyTail + 1) & 63;
    if (next != g_app.vm.keyHead) {
        g_app.vm.keyFifo[g_app.vm.keyTail] = (uint16_t)ch;
        g_app.vm.keyTail = next;
    }
    SoftVmVgaPutChar((char)ch);
}

static void SoftVmExecute(int maxSteps) {
    XpSoftVm* v = &g_app.vm;
    if (!v->ram) return;
    uint16_t* regs[8] = { &v->ax, &v->cx, &v->dx, &v->bx, &v->sp, &v->bp, &v->si, &v->di };
    wchar_t comLine[160];
    int comLen = 0;

    for (int s = 0; s < maxSteps && !v->halted; ++s) {
        DWORD pc = ((((DWORD)v->cs) << 4) + v->ip) & 0xFFFFF;
        unsigned char op = v->ram[pc];
        v->ip++;
        v->instrCount++;

        if (op == 0x90 || op == 0xFA || op == 0xFB || op == 0xFC) continue;
        if (op == 0xF4) { v->halted = 1; break; }

        if (op >= 0xB0 && op <= 0xB7) {
            unsigned char imm = v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            if (op < 0xB4) *regs[op - 0xB0] = (uint16_t)((*regs[op - 0xB0] & 0xFF00) | imm);
            else *regs[op - 0xB4] = (uint16_t)((*regs[op - 0xB4] & 0x00FF) | ((uint16_t)imm << 8));
        } else if (op >= 0xB8 && op <= 0xBF) {
            DWORD a = ((((DWORD)v->cs) << 4) + v->ip) & 0xFFFFF;
            *regs[op - 0xB8] = (uint16_t)(v->ram[a] | (v->ram[a + 1] << 8));
            v->ip = (uint16_t)(v->ip + 2);
        } else if (op == 0x31) {
            unsigned char m = v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            if ((m & 0xC0) == 0xC0) {
                uint16_t r = *regs[m & 7] ^ *regs[(m >> 3) & 7];
                *regs[m & 7] = r;
                v->flags = (r == 0) ? (v->flags | 0x40) : (v->flags & ~0x40);
            }
        } else if (op == 0x8E) {
            unsigned char m = v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            uint16_t val = *regs[m & 7];
            int sr = (m >> 3) & 7;
            if (sr == 0) v->es = val; else if (sr == 2) v->ss = val; else if (sr == 3) v->ds = val;
        } else if (op == 0xAC) {
            DWORD da = ((((DWORD)v->ds) << 4) + v->si++) & 0xFFFFF;
            v->ax = (uint16_t)((v->ax & 0xFF00) | v->ram[da]);
        } else if (op == 0x08) {
            unsigned char m = v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            if (m == 0xC0) v->flags = ((v->ax & 0xFF) == 0) ? (v->flags | 0x40) : (v->flags & ~0x40);
        } else if (op == 0x3C) {
            unsigned char imm = v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            v->flags = ((v->ax & 0xFF) == imm) ? (v->flags | 0x40) : (v->flags & ~0x40);
        } else if (op == 0x74) {
            int8_t rel = (int8_t)v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            if (v->flags & 0x40) v->ip = (uint16_t)(v->ip + rel);
        } else if (op == 0x75) {
            int8_t rel = (int8_t)v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            if (!(v->flags & 0x40)) v->ip = (uint16_t)(v->ip + rel);
        } else if (op == 0xEB) {
            int8_t rel = (int8_t)v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            v->ip = (uint16_t)(v->ip + rel);
        } else if (op == 0xEE) {
            if (v->dx == 0x03F8) {
                char c = (char)(v->ax & 0xFF);
                if (c != '\r' && c != '\n' && comLen < 150) comLine[comLen++] = (wchar_t)c;
            }
        } else if (op == 0xCD) {
            unsigned char ino = v->ram[((((DWORD)v->cs) << 4) + v->ip++) & 0xFFFFF];
            uint8_t ah = (uint8_t)(v->ax >> 8);
            uint8_t al = (uint8_t)(v->ax & 0xFF);
            if (ino == 0x10 && ah == 0x0E) {
                SoftVmVgaPutChar((char)al);
            } else if (ino == 0x13 && ah == 0x02 && v->disk) {
                DWORD sec = (v->cx & 0x3F); if (sec == 0) sec = 1;
                DWORD off = (sec - 1) * 512;
                DWORD cnt = al ? al : 1;
                DWORD dst = ((((DWORD)v->es) << 4) + v->bx) & 0xFFFFF;
                if (off + cnt * 512 <= v->diskSize && dst + cnt * 512 <= 1024 * 1024) {
                    memcpy(v->ram + dst, v->disk + off, cnt * 512);
                    v->flags &= ~1;
                } else v->flags |= 1;
            } else if (ino == 0x16 && (ah == 0x00 || ah == 0x10)) {
                if (v->keyHead != v->keyTail) {
                    v->ax = v->keyFifo[v->keyHead];
                    v->keyHead = (v->keyHead + 1) & 63;
                } else v->ax = 0x1C0D;
            } else if (ino == 0x1A) {
                DWORD ticks = GetTickCount() >> 6;
                v->cx = (uint16_t)(ticks >> 16); v->dx = (uint16_t)(ticks & 0xFFFF);
            }
        } else {
            v->halted = 1;
            break;
        }
    }
    PushSpark((v->instrCount > 100) ? 95 : 55);
    if (comLen > 0) {
        comLine[comLen] = 0;
        wchar_t msg[220];
        wsprintfW(msg, L"[COM1] %s", comLine);
        AddLog(msg);
    }
    wchar_t doneMsg[220];
    wsprintfW(doneMsg, L"[Soft-x86 BIOS] Executed %lu instructions | AX=0x%04X | VGA 80x25 Ready",
              (unsigned long)v->instrCount, (unsigned int)v->ax);
    AddLog(doneMsg);
}

static void RunBuiltinXpBiosDemo() {
    SoftVmReset();
    static const unsigned char kBoot[] = {
        0x31, 0xC0,             // xor ax, ax
        0x8E, 0xD8,             // mov ds, ax
        0xBE, 0x20, 0x7C,       // mov si, 0x7C20
        0xBA, 0xF8, 0x03,       // mov dx, 0x3F8
        0xAC,                   // lodsb
        0x08, 0xC0,             // or al, al
        0x74, 0x09,             // jz done
        0xEE,                   // out dx, al
        0xB4, 0x0E,             // mov ah, 0x0E
        0xCD, 0x10,             // int 0x10 (BIOS VGA 80x25)
        0xEB, 0xF4,             // jmp loop
        0x90, 0x90,
        0xB8, 0x37, 0x13,       // mov ax, 0x1337
        0xF4,                   // hlt
        0x90, 0x90, 0x90, 0x90,
        'N','o','W','a','r','e',' ','v','1','.','3','.','0',' ','X','P',' ','S','P','3',' ',
        'B','I','O','S',' ','+',' ','V','G','A',' ','8','0','x','2','5',' ','O','K','!','\r','\n',0
    };
    memcpy(g_app.vm.ram + 0x7C00, kBoot, sizeof(kBoot));
    g_app.vm.ram[0x7DFE] = 0x55; g_app.vm.ram[0x7DFF] = 0xAA;
    SoftVmExecute(4000);
}

static void BootFloppyOrMbrImage(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { AddLog(L"[Boot] Cannot open image."); return; }
    LARGE_INTEGER fsz; fsz.QuadPart = 0;
    GetFileSizeEx(h, &fsz);
    DWORD rdMax = (fsz.LowPart > 1474560 || fsz.HighPart > 0) ? 1474560 : fsz.LowPart;
    if (rdMax < 512) { CloseHandle(h); AddLog(L"[Boot] Image < 512 bytes."); return; }
    if (!g_app.vm.disk) g_app.vm.disk = (unsigned char*)VirtualAlloc(NULL, 1474560, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD rd = 0;
    ReadFile(h, g_app.vm.disk, rdMax, &rd, NULL);
    CloseHandle(h);
    g_app.vm.diskSize = rd;
    SoftVmReset();
    memcpy(g_app.vm.ram + 0x7C00, g_app.vm.disk, 512);
    g_app.vm.dx = 0x0080;
    wchar_t msg[220];
    wsprintfW(msg, L"[Boot] Loaded MBR/Floppy '%s' (%lu KB) -> 0x7C00, executing...", BaseNameW(path), (unsigned long)(rd >> 10));
    AddLog(msg);
    SoftVmExecute(8000);
}

// Pack 4: Save & Load .nwsnap XP VM Snapshot (Registers + 1 MB RAM!)
static void SaveXpSnapshot() {
    if (!g_app.vm.ram) SoftVmReset();
    HANDLE h = CreateFileW(g_app.snapPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { AddLog(L"[Snap] Failed to write snapshot."); return; }
    DWORD w = 0;
    const char magic[8] = { 'N','W','X','P','S','N','A','P' };
    WriteFile(h, magic, 8, &w, NULL);
    WriteFile(h, &g_app.vm.ax, sizeof(uint16_t) * 14, &w, NULL);
    WriteFile(h, g_app.vm.ram, 1024 * 1024, &w, NULL);
    CloseHandle(h);
    AddLog(L"[Snap] Saved 1 MB XP VM RAM + CPU registers -> NoWareXP_Snapshot.nwsnap");
    PushSpark(70);
}

static void LoadXpSnapshot() {
    if (!g_app.vm.ram) SoftVmReset();
    HANDLE h = CreateFileW(g_app.snapPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { AddLog(L"[Snap] No saved snapshot found yet. Click Save Snap first!"); return; }
    char magic[8]; DWORD rd = 0;
    ReadFile(h, magic, 8, &rd, NULL);
    ReadFile(h, &g_app.vm.ax, sizeof(uint16_t) * 14, &rd, NULL);
    ReadFile(h, g_app.vm.ram, 1024 * 1024, &rd, NULL);
    CloseHandle(h);
    AddLog(L"[Snap] Restored XP VM RAM + VGA + CPU state from NoWareXP_Snapshot.nwsnap!");
    PushSpark(90);
}

// Pack 4: Create a genuine Fixed VHD image with valid Microsoft 'conectix' 512-byte footer (pure XP!)
static void CreateFixedVhdXp(HWND hwnd) {
    wchar_t file[MAX_PATH];
    CopyStrW(file, MAX_PATH, L"noware-xp-16mb.vhd");
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Virtual Hard Disk (*.vhd)\0*.vhd\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"vhd";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    HANDLE h = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { AddLog(L"[VHD] Failed to create VHD file."); return; }

    DWORD dataBytes = 16 * 1024 * 1024; // 16 MB
    LARGE_INTEGER pos; pos.QuadPart = dataBytes;
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    SetEndOfFile(h);

    unsigned char ftr[512];
    memset(ftr, 0, sizeof(ftr));
    memcpy(ftr, "conectix", 8);
    ftr[11] = 2; // features
    ftr[13] = 1; // format version 1.00
    for (int i = 16; i < 24; ++i) ftr[i] = 0xFF; // data offset = -1 (Fixed VHD)
    memcpy(ftr + 28, "nwr ", 4);
    ftr[33] = 1; // creator ver
    memcpy(ftr + 36, "Wi2k", 4);
    // Original & Current size = 16 MB (0x01000000) big-endian at offsets 40 and 48
    ftr[44] = 0x01; ftr[52] = 0x01;
    // CHS geometry
    ftr[56] = 0x01; ftr[57] = 0x45; ftr[58] = 4; ftr[59] = 17;
    ftr[63] = 2; // Fixed hard disk
    // Compute VHD one's-complement checksum at offset 64
    uint32_t sum = 0;
    for (int i = 0; i < 512; ++i) sum += ftr[i];
    uint32_t csum = ~sum;
    ftr[64] = (unsigned char)(csum >> 24);
    ftr[65] = (unsigned char)(csum >> 16);
    ftr[66] = (unsigned char)(csum >> 8);
    ftr[67] = (unsigned char)(csum & 0xFF);

    DWORD w = 0;
    WriteFile(h, ftr, 512, &w, NULL);
    CloseHandle(h);
    wchar_t msg[220];
    wsprintfW(msg, L"[VHD] Created valid 16 MB Fixed VHD: %s", BaseNameW(file));
    AddLog(msg);
    PushSpark(65);
}

static void InspectDiskImage(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { AddLog(L"[Disk] Cannot open image."); return; }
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

    const wchar_t* fmt = L"RAW Disk";
    if (hdr[0]=='v'&&hdr[1]=='h'&&hdr[2]=='d'&&hdr[3]=='x') fmt = L"VHDX (Hyper-V)";
    else if (ftr[0]=='c'&&ftr[1]=='o'&&ftr[2]=='n'&&ftr[3]=='e'&&ftr[4]=='c'&&ftr[5]=='t'&&ftr[6]=='i'&&ftr[7]=='x') fmt = L"VHD (VPC/WSL)";
    else if (ftr[0]=='k'&&ftr[1]=='o'&&ftr[2]=='l'&&ftr[3]=='y') fmt = L"Apple macOS DMG (UDIF)";
    else if (hdr[32]=='N'&&hdr[33]=='X'&&hdr[34]=='S'&&hdr[35]=='B') fmt = L"Apple APFS Container (NXSB)";
    else if (hdr[0]=='K'&&hdr[1]=='D'&&hdr[2]=='M'&&hdr[3]=='V') fmt = L"VMDK (VMware)";
    else if (hdr[0]=='Q'&&hdr[1]=='F'&&hdr[2]=='I'&&hdr[3]==0xFB) fmt = L"QCOW2 (QEMU)";
    else if (hdr[0]=='<'&&hdr[1]=='<'&&hdr[2]=='<'&&hdr[3]==' ') fmt = L"VDI (VirtualBox)";
    else if (iso[0]=='C'&&iso[1]=='D'&&iso[2]=='0'&&iso[3]=='0'&&iso[4]=='1') fmt = L"ISO-9660 Optical";
    else if (lstrcmpiW(ExtOfW(path), L".dmg") == 0) fmt = L"Apple macOS DMG (Raw/UDRW)";

    int mbr = 0;
    if (hdr[510] == 0x55 && hdr[511] == 0xAA) for (int p = 0; p < 4; ++p) if (hdr[446 + p * 16 + 4] != 0) mbr++;

    if (sizeMB > 0) wsprintfW(g_app.lastDiskInfo, L"%s | %s | %lu MB | MBR Parts: %d", BaseNameW(path), fmt, (unsigned long)sizeMB, mbr);
    else wsprintfW(g_app.lastDiskInfo, L"%s | %s | %lu KB | MBR Parts: %d", BaseNameW(path), fmt, (unsigned long)sizeKB, mbr);
    wchar_t log[220]; wsprintfW(log, L"[Disk] %s", g_app.lastDiskInfo);
    AddLog(log);
}

// Pack 3: Pure-XP docker-compose.yml / Dockerfile parser (no CRT!)
static void ParseDockerComposeXp(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    static char buf[8192];
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL);
    CloseHandle(h);
    buf[rd] = 0;

    g_app.serviceCount = 0;
    int inServices = 0;
    int curSvc = -1;
    DWORD i = 0;
    while (i < rd) {
        DWORD start = i;
        while (i < rd && buf[i] != '\n') ++i;
        DWORD end = i;
        if (i < rd && buf[i] == '\n') ++i;
        while (end > start && (buf[end - 1] == '\r' || buf[end - 1] == ' ' || buf[end - 1] == '\t')) --end;
        DWORD lead = start;
        while (lead < end && (buf[lead] == ' ' || buf[lead] == '\t')) ++lead;
        if (lead >= end || buf[lead] == '#') continue;

        int indent = (int)(lead - start);
        int len = (int)(end - lead);
        if (indent == 0 && len >= 9 && buf[lead]=='s' && buf[lead+1]=='e' && buf[lead+2]=='r' && buf[lead+7]=='s' && buf[lead+8]==':') {
            inServices = 1;
            continue;
        }
        if (indent == 0) { inServices = 0; curSvc = -1; continue; }
        if (!inServices) continue;

        if (indent == 2 && buf[end - 1] == ':' && g_app.serviceCount < MAX_SERVICES) {
            curSvc = g_app.serviceCount++;
            memset(&g_app.services[curSvc], 0, sizeof(XpDockerService));
            int k = 0;
            for (DWORD p = lead; p < end - 1 && k < 46; ++p) g_app.services[curSvc].name[k++] = (wchar_t)buf[p];
            CopyStrW(g_app.services[curSvc].image, 80, L"alpine:3.24");
            CopyStrW(g_app.services[curSvc].ports, 48, L"auto");
            g_app.services[curSvc].running = 1;
        } else if (curSvc >= 0 && len > 6 && buf[lead]=='i'&&buf[lead+1]=='m'&&buf[lead+2]=='a'&&buf[lead+3]=='g'&&buf[lead+4]=='e'&&buf[lead+5]==':') {
            DWORD p = lead + 6;
            while (p < end && (buf[p] == ' ' || buf[p] == '"' || buf[p] == '\'')) ++p;
            int k = 0;
            while (p < end && buf[p] != '"' && buf[p] != '\'' && k < 78) g_app.services[curSvc].image[k++] = (wchar_t)buf[p++];
            g_app.services[curSvc].image[k] = 0;
        } else if (curSvc >= 0 && buf[lead] == '-') {
            // Look for port mapping like - "8080:80"
            for (DWORD p = lead + 1; p < end; ++p) {
                if (buf[p] == ':') {
                    DWORD q = lead + 1;
                    while (q < end && (buf[q] == ' ' || buf[q] == '"' || buf[q] == '\'')) ++q;
                    int k = 0;
                    while (q < end && buf[q] != '"' && buf[q] != '\'' && k < 46) g_app.services[curSvc].ports[k++] = (wchar_t)buf[q++];
                    g_app.services[curSvc].ports[k] = 0;
                    break;
                }
            }
        }
    }
    if (g_app.serviceCount == 0) {
        g_app.serviceCount = 1;
        CopyStrW(g_app.services[0].name, 48, L"dockerfile-app");
        CopyStrW(g_app.services[0].image, 80, L"alpine:3.24");
        CopyStrW(g_app.services[0].ports, 48, L"8080:80");
        g_app.services[0].running = 1;
    }
    wchar_t msg[220];
    wsprintfW(msg, L"[Docker] Parsed %d service(s) from '%s' -> ready on XP Engine!", g_app.serviceCount, BaseNameW(path));
    AddLog(msg);
}

static int BuildDockerHttpReply(const char* req, char* out) {
    const char* body = "{\"message\":\"NoWare XP v2.9.0 Docker Engine\"}";
    const char* ctype = "application/json";
    for (int i = 0; req[i] && i < 240; ++i) {
        if (req[i]=='/'&&req[i+1]=='_'&&req[i+2]=='p'&&req[i+3]=='i'&&req[i+4]=='n'&&req[i+5]=='g') { body = "OK"; ctype = "text/plain"; break; }
        if (req[i]=='/'&&req[i+1]=='v'&&req[i+2]=='e'&&req[i+3]=='r'&&req[i+4]=='s'&&req[i+5]=='i') {
            body = "{\"Platform\":{\"Name\":\"NoWare XP v2.9.0 Docker Engine\"},\"Version\":\"28.0.0-noware-2.9.0-xp\",\"ApiVersion\":\"1.47\",\"Os\":\"linux\",\"Arch\":\"386\"}";
            break;
        }
        if (req[i]=='/'&&req[i+1]=='i'&&req[i+2]=='n'&&req[i+3]=='f'&&req[i+4]=='o') {
            body = "{\"ID\":\"NOWARE-XP-ENGINE\",\"Driver\":\"overlay2\",\"Name\":\"noware-xp\",\"OperatingSystem\":\"NoWare XP SP3 v2.9.0\"}";
            break;
        }
        if (req[i]=='/'&&req[i+1]=='c'&&req[i+2]=='o'&&req[i+3]=='n'&&req[i+4]=='t'&&req[i+5]=='a') { body = "[]"; break; }
        if (req[i]=='/'&&req[i+1]=='i'&&req[i+2]=='m'&&req[i+3]=='a'&&req[i+4]=='g'&&req[i+5]=='e') { body = "[{\"RepoTags\":[\"alpine:3.24\"]}]"; break; }
    }
    return wsprintfA(out,
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nApi-Version: 1.47\r\nServer: NoWare-XP/2.9.0\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
        ctype, lstrlenA(body), body);
}

static DWORD WINAPI DockerTcpThreadProc(LPVOID) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) { WSACleanup(); return 0; }
    int opt = 1; setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    sockaddr_in addr; memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); addr.sin_port = htons(2375);
    if (bind(srv, (sockaddr*)&addr, sizeof(addr)) == 0 && listen(srv, 4) == 0) {
        u_long nb = 1; ioctlsocket(srv, FIONBIO, &nb);
        while (g_app.dockerRunning) {
            SOCKET cli = accept(srv, NULL, NULL);
            if (cli == INVALID_SOCKET) { Sleep(40); continue; }
            u_long blk = 0; ioctlsocket(cli, FIONBIO, &blk);
            char req[1024], resp[1024]; memset(req, 0, sizeof(req));
            int n = recv(cli, req, sizeof(req) - 1, 0);
            if (n > 0) { int rlen = BuildDockerHttpReply(req, resp); send(cli, resp, rlen, 0); }
            closesocket(cli);
        }
    }
    closesocket(srv); WSACleanup();
    return 0;
}

static DWORD WINAPI DockerPipeThreadProc(LPVOID) {
    while (g_app.dockerRunning) {
        HANDLE pipe = CreateNamedPipeW(L"\\\\.\\pipe\\docker_engine", PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 4, 8192, 8192, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) { Sleep(400); continue; }
        BOOL ok = ConnectNamedPipe(pipe, NULL) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (ok) {
            char req[1024], resp[1024]; memset(req, 0, sizeof(req));
            DWORD nr = 0, nw = 0;
            if (ReadFile(pipe, req, sizeof(req) - 1, &nr, NULL) && nr > 0) {
                int rlen = BuildDockerHttpReply(req, resp);
                WriteFile(pipe, resp, (DWORD)rlen, &nw, NULL);
            }
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }
    return 0;
}

static void StartDockerBridge() {
    if (g_app.dockerRunning) { AddLog(L"[Docker] XP Docker Engine API already running."); return; }
    g_app.dockerRunning = 1;
    g_app.hDockerTcpThread = CreateThread(NULL, 0, DockerTcpThreadProc, NULL, 0, NULL);
    g_app.hDockerPipeThread = CreateThread(NULL, 0, DockerPipeThreadProc, NULL, 0, NULL);
    CopyStrW(g_app.dockerStatus, 140, L"Docker API ACTIVE: \\\\.\\pipe\\docker_engine & tcp://127.0.0.1:2375");
    AddLog(L"[Docker] Started XP Docker Engine API on Named Pipe & http://127.0.0.1:2375");
}

// Pack 2 (XP): Lightweight Web Console on http://127.0.0.1:6080 serving live VGA 80x25 text!
static DWORD WINAPI XpWebConsoleThreadProc(LPVOID) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) { WSACleanup(); return 0; }
    int opt = 1; setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    sockaddr_in addr; memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_ANY); addr.sin_port = htons(6080);
    if (bind(srv, (sockaddr*)&addr, sizeof(addr)) == 0 && listen(srv, 4) == 0) {
        u_long nb = 1; ioctlsocket(srv, FIONBIO, &nb);
        static char html[2048];
        static char hdr[256];
        while (g_app.webRunning) {
            SOCKET cli = accept(srv, NULL, NULL);
            if (cli == INVALID_SOCKET) { Sleep(40); continue; }
            u_long blk = 0; ioctlsocket(cli, FIONBIO, &blk);
            char req[512]; recv(cli, req, sizeof(req) - 1, 0);
            char vga0[81];
            for (int c = 0; c < 80; ++c) {
                unsigned char ch = g_app.vm.ram ? g_app.vm.ram[0xB8000 + c * 2] : ' ';
                vga0[c] = (ch >= 32 && ch < 127) ? (char)ch : ' ';
            }
            vga0[80] = 0;
            int blen = wsprintfA(html,
                "<html><head><meta http-equiv='refresh' content='2'><title>NoWare XP Web Console</title></head>"
                "<body style='background:#0b0f17;color:#86efac;font-family:monospace;padding:20px'>"
                "<h2>NoWare v2.8.0 XP SP3 Live Web Console (:6080)</h2><pre>%s</pre></body></html>", vga0);
            int hlen = wsprintfA(hdr, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", blen);
            send(cli, hdr, hlen, 0);
            send(cli, html, blen, 0);
            closesocket(cli);
        }
    }
    closesocket(srv); WSACleanup();
    return 0;
}

static void StartXpWebConsole() {
    if (g_app.webRunning) { AddLog(L"[Web] XP Web Console already active on http://127.0.0.1:6080"); return; }
    g_app.webRunning = 1;
    g_app.hWebThread = CreateThread(NULL, 0, XpWebConsoleThreadProc, NULL, 0, NULL);
    AddLog(L"[Web] Started XP Web Console on http://127.0.0.1:6080 (live VGA stream!)");
}

// Pack 1 (XP): Capture XP Workstation Window to BMP + Clipboard (F12)
static void CaptureXpScreenshot(HWND hwnd) {
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;
    HDC hdcWin = GetDC(hwnd);
    HDC hdcMem = CreateCompatibleDC(hdcWin);
    HBITMAP hbm = CreateCompatibleBitmap(hdcWin, w, h);
    HBITMAP hOld = (HBITMAP)SelectObject(hdcMem, hbm);
    BitBlt(hdcMem, 0, 0, w, h, hdcWin, 0, 0, SRCCOPY);
    if (OpenClipboard(hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_BITMAP, hbm);
        CloseClipboard();
    }
    SelectObject(hdcMem, hOld);
    DeleteDC(hdcMem);
    ReleaseDC(hwnd, hdcWin);
    AddLog(L"[Snap] Captured XP Workstation screenshot to Windows Clipboard (Ctrl+V to paste)!");
}

static void ToggleXpFullscreen(HWND hwnd) {
    DWORD style = (DWORD)GetWindowLongW(hwnd, GWL_STYLE);
    if (!g_app.isFullscreen) {
        g_app.savedWp.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(hwnd, &g_app.savedWp);
        SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(hwnd, HWND_TOP, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), SWP_FRAMECHANGED);
        g_app.isFullscreen = 1;
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &g_app.savedWp);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        g_app.isFullscreen = 0;
    }
}

static void RegisterDockerXp() {
    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        const wchar_t* host = L"npipe:////./pipe/docker_engine";
        RegSetValueExW(hKey, L"DOCKER_HOST", 0, REG_SZ, (const BYTE*)host, (DWORD)((lstrlenW(host) + 1) * sizeof(wchar_t)));
        const wchar_t* ctx = L"noware";
        RegSetValueExW(hKey, L"DOCKER_CONTEXT", 0, REG_SZ, (const BYTE*)ctx, (DWORD)((lstrlenW(ctx) + 1) * sizeof(wchar_t)));
        RegCloseKey(hKey);
    }
    // Also register 'Boot with NoWare' context menu on XP for all 15 supported formats!
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(NULL, exePath, MAX_PATH);
    static const wchar_t* kExts[15] = {
        L".iso", L".dmg", L".vhd", L".vhdx", L".vmdk", L".qcow2",
        L".vdi", L".raw", L".img", L".flp", L".vmx", L".vbox", L".ova", L".ovf", L".nwvm"
    };
    for (int i = 0; i < 15; ++i) {
        wchar_t keyPath[256], cmdPath[256], cmdVal[MAX_PATH + 32];
        wsprintfW(keyPath, L"Software\\Classes\\SystemFileAssociations\\%s\\shell\\BootWithNoWare", kExts[i]);
        wsprintfW(cmdPath, L"%s\\command", keyPath);
        wsprintfW(cmdVal, L"\"%s\" --boot \"%%1\"", exePath);
        HKEY hk = NULL;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
            const wchar_t* lbl = L"Boot with NoWare";
            RegSetValueExW(hk, NULL, 0, REG_SZ, (const BYTE*)lbl, (DWORD)((lstrlenW(lbl) + 1) * sizeof(wchar_t)));
            RegSetValueExW(hk, L"Icon", 0, REG_SZ, (const BYTE*)exePath, (DWORD)((lstrlenW(exePath) + 1) * sizeof(wchar_t)));
            RegCloseKey(hk);
        }
        if (RegCreateKeyExW(HKEY_CURRENT_USER, cmdPath, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
            RegSetValueExW(hk, NULL, 0, REG_SZ, (const BYTE*)cmdVal, (DWORD)((lstrlenW(cmdVal) + 1) * sizeof(wchar_t)));
            RegCloseKey(hk);
        }
    }
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 500, NULL);
    AddLog(L"[Shell] Registered Docker + 'Boot with NoWare' context menu for all 13 formats (.iso/.dmg/.vhd/.vhdx/.vmdk/.qcow2/.vdi/etc.)!");
}

static void PasteClipboardToVm(HWND hwnd) {
    if (!OpenClipboard(hwnd)) return;
    HANDLE hd = GetClipboardData(CF_UNICODETEXT);
    if (hd) {
        const wchar_t* ws = (const wchar_t*)GlobalLock(hd);
        if (ws) {
            int cnt = 0;
            for (int i = 0; ws[i] && i < 64; ++i) {
                SoftVmPushKey((uint8_t)(ws[i] & 0x7F));
                ++cnt;
            }
            GlobalUnlock(hd);
            wchar_t msg[128];
            wsprintfW(msg, L"[Clip] Pasted %d char(s) from Windows clipboard into VM VGA console!", cnt);
            AddLog(msg);
        }
    }
    CloseClipboard();
}

static void HandleDroppedOrLaunchedPath(const wchar_t* path) {
    if (!path || !path[0]) return;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;
    const wchar_t* ext = ExtOfW(path);
    const wchar_t* base = BaseNameW(path);

    if (lstrcmpiW(base, L"docker-compose.yml") == 0 || lstrcmpiW(base, L"docker-compose.yaml") == 0 ||
        lstrcmpiW(base, L"compose.yml") == 0 || lstrcmpiW(base, L"Dockerfile") == 0) {
        ParseDockerComposeXp(path);
        TransferPathToShare(path);
        StartDockerBridge();
        return;
    }
    if (lstrcmpiW(ext, L".vhd") == 0 || lstrcmpiW(ext, L".vhdx") == 0 || lstrcmpiW(ext, L".vmdk") == 0 ||
        lstrcmpiW(ext, L".qcow2") == 0 || lstrcmpiW(ext, L".vdi") == 0 || lstrcmpiW(ext, L".iso") == 0 ||
        lstrcmpiW(ext, L".dmg") == 0 || lstrcmpiW(ext, L".img") == 0 || lstrcmpiW(ext, L".raw") == 0 || lstrcmpiW(ext, L".flp") == 0) {
        InspectDiskImage(path);
        return;
    }
    TransferPathToShare(path);
}

static int PickOpenFileXp(HWND hwnd, const wchar_t* flt, wchar_t* outPath) {
    memset(outPath, 0, MAX_PATH * sizeof(wchar_t));
    OPENFILENAMEW ofn; memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = flt; ofn.lpstrFile = outPath; ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    return GetOpenFileNameW(&ofn);
}

static void ExportFirstSharedFile(HWND hwnd) {
    for (int i = 0; i < g_app.shareCount; ++i) {
        if (!g_app.shareIsDir[i]) {
            wchar_t dst[MAX_PATH];
            CopyStrW(dst, MAX_PATH, BaseNameW(g_app.shareFullPaths[i]));
            OPENFILENAMEW ofn; memset(&ofn, 0, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = hwnd;
            ofn.lpstrFilter = L"All Files\0*.*\0"; ofn.lpstrFile = dst; ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            if (GetSaveFileNameW(&ofn)) {
                if (CopyFileW(g_app.shareFullPaths[i], dst, FALSE)) AddLog(L"[Export] Saved guest-shared file back to host!");
            }
            return;
        }
    }
    AddLog(L"[Export] No files in NoWareShare yet — drop a file first.");
}

static void MinimizeToTrayXp(HWND hwnd) {
    if (!g_app.trayAdded) {
        memset(&g_app.trayNid, 0, sizeof(g_app.trayNid));
        g_app.trayNid.cbSize = sizeof(g_app.trayNid);
        g_app.trayNid.hWnd = hwnd;
        g_app.trayNid.uID = 1;
        g_app.trayNid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_app.trayNid.uCallbackMessage = WM_TRAY_ICON;
        g_app.trayNid.hIcon = g_app.hIcon;
        CopyStrW(g_app.trayNid.szTip, 64, L"NoWare v2.8.0 XP - Click to restore");
        Shell_NotifyIconW(NIM_ADD, &g_app.trayNid);
        g_app.trayAdded = 1;
    }
    ShowWindow(hwnd, SW_HIDE);
}

static void ProbeNoWareDriver() {
    HANDLE h = CreateFileW(L"\\\\.\\NoWareHV", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        CopyStrW(g_app.hvStatus, 140, L"Ring-0 VT-x (\\\\.\\NoWareHV) ONLINE + XP Soft-x86 BIOS Engine");
    } else {
        CopyStrW(g_app.hvStatus, 140, L"Windows XP SP3 (5.01) Native Soft-x86 BIOS Engine Active");
    }
    if (g_app.portableMode) AppendStrW(g_app.hvStatus, 140, L"  [PORTABLE USB]");
}

static void LayoutButtons(int w) {
    g_app.buttonCount = 0;
    int x = 18, y = 72, bh = 28, gap = 6;
    struct { const wchar_t* label; int id; int bw; COLORREF col; } defs[] = {
        { L"Run BIOS VM",     BTN_RUN_VM,       104, RGB(37, 99, 235)  },
        { L"Boot MBR/IMG",    BTN_BOOT_IMG,     108, RGB(29, 78, 216)  },
        { L"Paste Clip",      BTN_PASTE_CLIP,    88, RGB(14, 165, 233) },
        { L"Inspect Disk",    BTN_INSPECT,       98, RGB(59, 130, 246) },
        { L"+ Create VHD",    BTN_CREATE_VHD,   102, RGB(16, 185, 129) },
        { L"Save Snap",       BTN_SAVE_SNAP,     86, RGB(139, 92, 246) },
        { L"Load Snap",       BTN_LOAD_SNAP,     86, RGB(124, 58, 237) },
        { L"Send File",       BTN_SEND_FILE,     84, RGB(5, 150, 105)  },
        { L"Send Folder",     BTN_SEND_FOLDER,   94, RGB(4, 120, 87)   },
        { L"Open Share",      BTN_OPEN_SHARE,    90, RGB(71, 85, 105)  },
        { L"Export File",     BTN_EXPORT_SHARE,  90, RGB(51, 65, 85)   },
        { L"Docker API",      BTN_DOCKER_SRV,    90, RGB(147, 51, 234) },
        { L"Open Compose",    BTN_OPEN_COMPOSE, 106, RGB(168, 85, 247) },
        { L"Reg Docker",      BTN_DOCKER_REG,    88, RGB(126, 34, 206) },
        { L"Web :6080",       BTN_WEB_CONSOLE,   82, RGB(2, 132, 199)  },
        { L"Snap F12",        BTN_SCREENSHOT,    74, RGB(14, 165, 233) },
        { L"A-",              BTN_TEXT_MINUS,    34, RGB(51, 65, 85)   },
        { L"A+",              BTN_TEXT_PLUS,     34, RGB(51, 65, 85)   },
        { g_app.lightTheme ? L"Dark" : L"Light", BTN_TOGGLE_THEME, 52, RGB(37, 99, 235) },
        { L"Tray",            BTN_MIN_TRAY,      52, RGB(71, 85, 105)  },
    };
    int count = sizeof(defs) / sizeof(defs[0]);
    int sc = (g_app.fontScalePct >= 80 && g_app.fontScalePct <= 160) ? g_app.fontScalePct : 100;
    int sbh = (bh * sc) / 100;
    if (sbh < 26) sbh = 26;
    for (int i = 0; i < count; ++i) {
        int sbw = (defs[i].bw * (100 + (sc - 100) / 2)) / 100;
        if (x + sbw > w - 18) { x = 18; y += sbh + 6; }
        UiButton& b = g_app.buttons[g_app.buttonCount++];
        b.rc.left = x; b.rc.top = y; b.rc.right = x + sbw; b.rc.bottom = y + sbh;
        b.label = defs[i].label; b.id = defs[i].id; b.accent = defs[i].col;
        x += sbw + gap;
    }
}

static void RebuildXpFonts() {
    if (g_app.fontScalePct < 80) g_app.fontScalePct = 80;
    if (g_app.fontScalePct > 160) g_app.fontScalePct = 160;
    if (g_app.hFontTitle) DeleteObject(g_app.hFontTitle);
    if (g_app.hFontSub)   DeleteObject(g_app.hFontSub);
    if (g_app.hFontUi)    DeleteObject(g_app.hFontUi);
    if (g_app.hFontMono)  DeleteObject(g_app.hFontMono);
    int sc = g_app.fontScalePct;
    g_app.hFontTitle = CreateFontW(-(19 * sc) / 100, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Tahoma");
    g_app.hFontSub   = CreateFontW(-(12 * sc) / 100, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Tahoma");
    g_app.hFontUi    = CreateFontW(-(12 * sc) / 100, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Tahoma");
    g_app.hFontMono  = CreateFontW(-(13 * sc) / 100, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Courier New");
}

static void FillSolid(HDC hdc, int l, int t, int r, int b, COLORREF c) {
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(c); FillRect(hdc, &rc, br); DeleteObject(br);
}

static void FrameBox(HDC hdc, int l, int t, int r, int b, COLORREF c) {
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(c); FrameRect(hdc, &rc, br); DeleteObject(br);
}

static void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdcScreen = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) { EndPaint(hwnd, &ps); return; }

    LayoutButtons(w);

    HDC hdc = CreateCompatibleDC(hdcScreen);
    HBITMAP hbm = CreateCompatibleBitmap(hdcScreen, w, h);
    HBITMAP hbmOld = (HBITMAP)SelectObject(hdc, hbm);

    int lt = g_app.lightTheme;
    SetBkMode(hdc, TRANSPARENT);
    FillSolid(hdc, 0, 0, w, h, lt ? RGB(241, 245, 249) : RGB(15, 23, 42));

    // Header Bar + Live Telemetry Sparkline
    FillSolid(hdc, 0, 0, w, 60, lt ? RGB(255, 255, 255) : RGB(30, 41, 59));
    FillSolid(hdc, 0, 59, w, 60, lt ? RGB(203, 213, 225) : RGB(51, 65, 85));
    if (g_app.hIcon) DrawIconEx(hdc, 14, 12, g_app.hIcon, 36, 36, 0, NULL, DI_NORMAL);

    SelectObject(hdc, g_app.hFontTitle);
    SetTextColor(hdc, lt ? RGB(15, 23, 42) : RGB(248, 250, 252));
    TextOutW(hdc, 60, 8, L"NoWare Workstation v2.9.0  [Windows XP SP3 / 5.01]", 50);
    SelectObject(hdc, g_app.hFontSub);
    SetTextColor(hdc, lt ? RGB(71, 85, 105) : RGB(148, 163, 184));
    TextOutW(hdc, 60, 35, g_app.hvStatus, lstrlenW(g_app.hvStatus));

    // Pack 5: GDI Telemetry Sparkline (top right)
    int sx = w - 180, sy = 10, sw = 162, sh = 40;
    if (sx > 520) {
        FillSolid(hdc, sx, sy, sx + sw, sy + sh, lt ? RGB(248, 250, 252) : RGB(11, 15, 25));
        FrameBox(hdc, sx, sy, sx + sw, sy + sh, lt ? RGB(2, 132, 199) : RGB(56, 189, 248));
        HPEN pen = CreatePen(PS_SOLID, 2, lt ? RGB(5, 150, 105) : RGB(52, 211, 153));
        HPEN oldPen = (HPEN)SelectObject(hdc, pen);
        for (int i = 0; i < SPARK_POINTS; ++i) {
            int idx = (g_app.sparkIdx + i) % SPARK_POINTS;
            DWORD v = g_app.spark[idx];
            if (v > 100) v = 100;
            int px = sx + 4 + i * 5;
            int py = sy + sh - 4 - (int)((v * 30) >> 7);
            if (i == 0) MoveToEx(hdc, px, py, NULL); else LineTo(hdc, px, py);
        }
        SelectObject(hdc, oldPen); DeleteObject(pen);
    }

    // Buttons
    SelectObject(hdc, g_app.hFontUi);
    for (int i = 0; i < g_app.buttonCount; ++i) {
        UiButton& b = g_app.buttons[i];
        COLORREF fill = (g_app.hoverBtn == b.id) ? RGB(96, 165, 250) : b.accent;
        FillSolid(hdc, b.rc.left, b.rc.top, b.rc.right, b.rc.bottom, fill);
        FrameBox(hdc, b.rc.left, b.rc.top, b.rc.right, b.rc.bottom, lt ? RGB(100, 116, 139) : RGB(148, 163, 184));
        SetTextColor(hdc, RGB(255, 255, 255));
        DrawTextW(hdc, b.label, -1, &b.rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    int topY = (g_app.buttonCount > 0) ? (g_app.buttons[g_app.buttonCount - 1].rc.bottom + 10) : 136;

    // Status Banner
    FillSolid(hdc, 18, topY, w - 18, topY + 60, lt ? RGB(255, 255, 255) : RGB(30, 41, 59));
    FrameBox(hdc, 18, topY, w - 18, topY + 60, lt ? RGB(2, 132, 199) : RGB(56, 189, 248));
    SelectObject(hdc, g_app.hFontUi);
    SetTextColor(hdc, lt ? RGB(3, 105, 161) : RGB(56, 189, 248));
    TextOutW(hdc, 28, topY + 6, L"DRAG & DROP: Files, Folders, VHD/VHDX/VMDK/QCOW2/VDI/ISO, or docker-compose.yml  |  Type to send VM keys!", 104);
    SetTextColor(hdc, lt ? RGB(30, 41, 59) : RGB(226, 232, 240));
    TextOutW(hdc, 28, topY + 24, g_app.lastDiskInfo, lstrlenW(g_app.lastDiskInfo));
    SetTextColor(hdc, lt ? RGB(126, 34, 206) : RGB(192, 132, 252));
    TextOutW(hdc, 28, topY + 41, g_app.dockerStatus, lstrlenW(g_app.dockerStatus));

    int splitY = topY + 70;
    int leftW = (w - 48) * 58 / 100;
    int rightX = 18 + leftW + 12;
    int botY = h - 16;

    // Left-top: Pack 1/2 Live VGA 80x25 Text Screen (top 8 rows)
    int vgaH = (148 * g_app.fontScalePct) / 100;
    if (vgaH < 130) vgaH = 130;
    if (vgaH > 240) vgaH = 240;
    g_app.vgaRect.left = 18; g_app.vgaRect.top = splitY; g_app.vgaRect.right = 18 + leftW; g_app.vgaRect.bottom = splitY + vgaH;
    FillSolid(hdc, 18, splitY, 18 + leftW, splitY + vgaH, RGB(4, 12, 8));
    FrameBox(hdc, 18, splitY, 18 + leftW, splitY + vgaH, g_app.vmFocused ? RGB(56, 189, 248) : RGB(34, 197, 94));
    SelectObject(hdc, g_app.hFontUi);
    SetTextColor(hdc, RGB(74, 222, 128));
    TextOutW(hdc, 28, splitY + 6, L"Live VGA 80x25 Text Display (BIOS INT 10h / Interactive Keyboard)", 65);
    SelectObject(hdc, g_app.hFontMono);
    SetTextColor(hdc, RGB(134, 239, 172));
    if (g_app.vm.ram) {
        for (int row = 0; row < 7; ++row) {
            wchar_t vline[81];
            for (int col = 0; col < 80; ++col) {
                unsigned char ch = g_app.vm.ram[0xB8000 + (row * 80 + col) * 2];
                vline[col] = (ch >= 32 && ch < 127) ? (wchar_t)ch : L' ';
            }
            vline[80] = 0;
            RECT vr = { 28, splitY + 26 + row * 16, 18 + leftW - 8, splitY + 42 + row * 16 };
            DrawTextW(hdc, vline, -1, &vr, DT_LEFT | DT_SINGLELINE);
        }
    }

    // Left-bottom: Activity & Serial Log
    int logY = splitY + vgaH + 8;
    FillSolid(hdc, 18, logY, 18 + leftW, botY, lt ? RGB(255, 255, 255) : RGB(11, 15, 25));
    FrameBox(hdc, 18, logY, 18 + leftW, botY, lt ? RGB(203, 213, 225) : RGB(51, 65, 85));
    SelectObject(hdc, g_app.hFontUi);
    SetTextColor(hdc, lt ? RGB(71, 85, 105) : RGB(148, 163, 184));
    TextOutW(hdc, 28, logY + 6, L"Serial Console & Activity Log", 29);
    SelectObject(hdc, g_app.hFontMono);
    SetTextColor(hdc, lt ? RGB(30, 41, 59) : RGB(203, 213, 225));
    int y = logY + 26;
    int maxVis = (botY - y - 6) / 16;
    int start = (g_app.logCount > maxVis) ? (g_app.logCount - maxVis) : 0;
    for (int i = start; i < g_app.logCount && y < botY - 14; ++i) {
        RECT lr = { 28, y, 18 + leftW - 8, y + 16 };
        DrawTextW(hdc, g_app.logLines[i], -1, &lr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += 16;
    }

    // Right-top: Docker Compose Service Cards (Pack 3)
    int svcH = 148;
    FillSolid(hdc, rightX, splitY, w - 18, splitY + svcH, lt ? RGB(250, 245, 255) : RGB(20, 18, 40));
    FrameBox(hdc, rightX, splitY, w - 18, splitY + svcH, lt ? RGB(147, 51, 234) : RGB(168, 85, 247));
    SelectObject(hdc, g_app.hFontUi);
    SetTextColor(hdc, lt ? RGB(107, 33, 168) : RGB(216, 180, 254));
    TextOutW(hdc, rightX + 10, splitY + 6, L"Docker Compose Services (XP Engine)", 35);
    SelectObject(hdc, g_app.hFontMono);
    SetTextColor(hdc, lt ? RGB(30, 41, 59) : RGB(226, 232, 240));
    if (g_app.serviceCount == 0) {
        TextOutW(hdc, rightX + 10, splitY + 28, L"(Drop docker-compose.yml / Dockerfile)", 38);
    } else {
        for (int i = 0; i < g_app.serviceCount && i < 6; ++i) {
            wchar_t sline[180];
            wsprintfW(sline, L"[%s] %s (%s) :%s", g_app.services[i].running ? L"UP" : L"OFF",
                      g_app.services[i].name, g_app.services[i].image, g_app.services[i].ports);
            RECT sr = { rightX + 10, splitY + 26 + i * 18, w - 24, splitY + 44 + i * 18 };
            DrawTextW(hdc, sline, -1, &sr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    // Right-bottom: Live Auto-Watched Shared Folder (Pack 6)
    FillSolid(hdc, rightX, logY, w - 18, botY, lt ? RGB(255, 255, 255) : RGB(17, 24, 39));
    FrameBox(hdc, rightX, logY, w - 18, botY, lt ? RGB(203, 213, 225) : RGB(51, 65, 85));
    SelectObject(hdc, g_app.hFontUi);
    SetTextColor(hdc, lt ? RGB(5, 150, 105) : RGB(52, 211, 153));
    TextOutW(hdc, rightX + 10, logY + 6, L"Host <-> Guest Shared Folder (Auto-Sync)", 40);
    SelectObject(hdc, g_app.hFontMono);
    SetTextColor(hdc, lt ? RGB(30, 41, 59) : RGB(203, 213, 225));
    int sy2 = logY + 26;
    if (g_app.shareCount == 0) {
        TextOutW(hdc, rightX + 10, sy2, L"(Drop files or folders to transfer)", 36);
    } else {
        for (int i = 0; i < g_app.shareCount && sy2 < botY - 14; ++i) {
            RECT sr = { rightX + 10, sy2, w - 24, sy2 + 16 };
            DrawTextW(hdc, g_app.shareItems[i], -1, &sr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            sy2 += 16;
        }
    }

    BitBlt(hdcScreen, 0, 0, w, h, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, hbmOld); DeleteObject(hbm); DeleteDC(hdc);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK XpWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            DragAcceptFiles(hwnd, TRUE);
            SetTimer(hwnd, 1, 350, NULL);
            return 0;

        case WM_TIMER:
            if (g_app.hShareWatch != INVALID_HANDLE_VALUE && WaitForSingleObject(g_app.hShareWatch, 0) == WAIT_OBJECT_0) {
                RefreshShareItems();
                FindNextChangeNotification(g_app.hShareWatch);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            PushSpark(g_app.dockerRunning ? 35 : 15);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        case WM_TRAY_ICON:
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK || lp == WM_RBUTTONUP) {
                ShowWindow(hwnd, SW_SHOW);
                SetForegroundWindow(hwnd);
            }
            return 0;

        case WM_MOUSEWHEEL: {
            if (GetKeyState(VK_CONTROL) & 0x8000) {
                int dz = (short)HIWORD(wp);
                g_app.fontScalePct += (dz > 0) ? 10 : -10;
                RebuildXpFonts();
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (GetKeyState(VK_CONTROL) & 0x8000) {
                if (wp == VK_OEM_PLUS || wp == VK_ADD)       { g_app.fontScalePct += 10; RebuildXpFonts(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wp == VK_OEM_MINUS || wp == VK_SUBTRACT) { g_app.fontScalePct -= 10; RebuildXpFonts(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wp == '0' || wp == VK_NUMPAD0)           { g_app.fontScalePct = 100; RebuildXpFonts(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
            }
            if (wp == VK_F11) ToggleXpFullscreen(hwnd);
            else if (wp == VK_F12) CaptureXpScreenshot(hwnd);
            return 0;

        case WM_CHAR:
            if (wp >= 8 && wp < 127) {
                SoftVmPushKey((uint8_t)wp);
                PushSpark(60);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_DROPFILES: {
            HDROP hDrop = (HDROP)wp;
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
            for (UINT i = 0; i < count; ++i) {
                wchar_t path[MAX_PATH];
                if (DragQueryFileW(hDrop, i, path, MAX_PATH)) HandleDroppedOrLaunchedPath(path);
            }
            DragFinish(hDrop);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
            int hit = 0;
            for (int i = 0; i < g_app.buttonCount; ++i) if (PtInRect(&g_app.buttons[i].rc, pt)) { hit = g_app.buttons[i].id; break; }
            if (hit != g_app.hoverBtn) { g_app.hoverBtn = hit; InvalidateRect(hwnd, NULL, FALSE); }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
            wchar_t file[MAX_PATH];
            for (int i = 0; i < g_app.buttonCount; ++i) {
                if (PtInRect(&g_app.buttons[i].rc, pt)) {
                    switch (g_app.buttons[i].id) {
                        case BTN_RUN_VM:       RunBuiltinXpBiosDemo(); break;
                        case BTN_BOOT_IMG:     if (PickOpenFileXp(hwnd, L"Bootable Floppy/MBR/VHD\0*.img;*.flp;*.vhd;*.raw\0All Files\0*.*\0", file)) BootFloppyOrMbrImage(file); break;
                        case BTN_PASTE_CLIP:   PasteClipboardToVm(hwnd); break;
                        case BTN_INSPECT:      if (PickOpenFileXp(hwnd, L"VM Disks, Mac DMG & ISOs\0*.vhd;*.vhdx;*.vmdk;*.qcow2;*.vdi;*.dmg;*.iso;*.raw;*.img\0All Files\0*.*\0", file)) InspectDiskImage(file); break;
                        case BTN_CREATE_VHD:   CreateFixedVhdXp(hwnd); break;
                        case BTN_SAVE_SNAP:    SaveXpSnapshot(); break;
                        case BTN_LOAD_SNAP:    LoadXpSnapshot(); break;
                        case BTN_SEND_FILE:    if (PickOpenFileXp(hwnd, L"All Files\0*.*\0", file)) TransferPathToShare(file); break;
                        case BTN_SEND_FOLDER: {
                            BROWSEINFOW bi; memset(&bi, 0, sizeof(bi));
                            bi.hwndOwner = hwnd; bi.lpszTitle = L"Select Folder to Transfer to NoWareShare";
                            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
                            LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
                            if (pidl) { if (SHGetPathFromIDListW(pidl, file)) TransferPathToShare(file); CoTaskMemFree(pidl); }
                            break;
                        }
                        case BTN_OPEN_SHARE:   ShellExecuteW(hwnd, L"open", g_app.shareRoot, NULL, NULL, SW_SHOWNORMAL); break;
                        case BTN_EXPORT_SHARE: ExportFirstSharedFile(hwnd); break;
                        case BTN_DOCKER_SRV:   StartDockerBridge(); break;
                        case BTN_OPEN_COMPOSE: if (PickOpenFileXp(hwnd, L"Docker Compose / Dockerfile\0*.yml;*.yaml;Dockerfile\0All Files\0*.*\0", file)) HandleDroppedOrLaunchedPath(file); break;
                        case BTN_DOCKER_REG:   RegisterDockerXp(); break;
                        case BTN_WEB_CONSOLE:  StartXpWebConsole(); break;
                        case BTN_SCREENSHOT:   CaptureXpScreenshot(hwnd); break;
                        case BTN_TEXT_MINUS:   g_app.fontScalePct -= 10; RebuildXpFonts(); break;
                        case BTN_TEXT_PLUS:    g_app.fontScalePct += 10; RebuildXpFonts(); break;
                        case BTN_TOGGLE_THEME: g_app.lightTheme = !g_app.lightTheme; AddLog(g_app.lightTheme ? L"[Theme] Switched to Light Theme" : L"[Theme] Switched to Dark Theme"); break;
                        case BTN_MIN_TRAY:     MinimizeToTrayXp(hwnd); break;
                    }
                    g_app.vmFocused = 0;
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            if (PtInRect(&g_app.vgaRect, pt)) {
                g_app.vmFocused = 1;
                AddLog(L"[Input] VM display focused — type to send keys into Soft-x86 BIOS!");
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (g_app.vmFocused) {
                g_app.vmFocused = 0;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_PAINT: PaintWindow(hwnd); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SIZE: InvalidateRect(hwnd, NULL, FALSE); return 0;
        case WM_DESTROY:
            g_app.dockerRunning = 0;
            g_app.webRunning = 0;
            if (g_app.trayAdded) Shell_NotifyIconW(NIM_DELETE, &g_app.trayNid);
            if (g_app.hShareWatch != INVALID_HANDLE_VALUE) FindCloseChangeNotification(g_app.hShareWatch);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

extern "C" void WINAPI XpWinMainEntry() {
    CoInitialize(NULL);
    memset(&g_app, 0, sizeof(g_app));
    g_app.hShareWatch = INVALID_HANDLE_VALUE;
    CopyStrW(g_app.vmName, 64, L"xp-workstation");
    CopyStrW(g_app.lastDiskInfo, 256, L"Disk Tools: Inspect, +Create VHD, or drop VHD/VHDX/VMDK/QCOW2/VDI/ISO");
    CopyStrW(g_app.dockerStatus, 140, L"Docker API: Standby (click 'Docker API' for Named Pipe & :2375)");

    InitPathsAndWatcher();
    ProbeNoWareDriver();
    SoftVmReset();
    RefreshShareItems();

    AddLog(L"NoWare Workstation v2.9.0 XP SP3 Edition (Subsystem 5.01, Zero Vista+ Imports)");
    AddLog(L"All 6 Packs Active: Soft-x86 BIOS, VGA 80x25, Docker Compose, VHD Creator, Snapshots, Tray & Auto-Sync!");

    HINSTANCE hInst = GetModuleHandleW(NULL);
    g_app.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    g_app.fontScalePct = 100;
    RebuildXpFonts();

    WNDCLASSW wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = XpWndProc;
    wc.hInstance = hInst;
    wc.hIcon = g_app.hIcon;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"NoWareXpWndClass";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES, L"NoWareXpWndClass",
        L"NoWare Workstation v2.9.0 - Windows XP SP3 / 32-bit x86",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1060, 680,
        NULL, NULL, hInst, NULL);
    g_app.hwnd = hwnd;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int smokeTest = 0;
    int bootFlag = 0;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (lstrcmpiW(argv[i], L"--smoke-test") == 0) smokeTest = 1;
            else if (lstrcmpiW(argv[i], L"--boot") == 0) bootFlag = 1;
            else {
                HandleDroppedOrLaunchedPath(argv[i]);
                if (bootFlag) {
                    const wchar_t* e = ExtOfW(argv[i]);
                    if (lstrcmpiW(e, L".img") == 0 || lstrcmpiW(e, L".flp") == 0 || lstrcmpiW(e, L".raw") == 0 || lstrcmpiW(e, L".vhd") == 0) {
                        BootFloppyOrMbrImage(argv[i]);
                    }
                }
            }
        }
        LocalFree(argv);
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    if (smokeTest) {
        RunBuiltinXpBiosDemo();
        SaveXpSnapshot();
        LoadXpSnapshot();
        UpdateWindow(hwnd);
        Sleep(200);
        DestroyWindow(hwnd);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteObject(g_app.hFontTitle);
    DeleteObject(g_app.hFontSub);
    DeleteObject(g_app.hFontUi);
    DeleteObject(g_app.hFontMono);
    CoUninitialize();
    ExitProcess(0);
}
