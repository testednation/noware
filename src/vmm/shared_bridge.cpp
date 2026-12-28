#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "noware/shared_bridge.h"
#include "noware/features.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <sstream>

namespace noware::share {

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

static std::string UrlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            char hx[3] = { in[i + 1], in[i + 2], 0 };
            out.push_back((char)std::strtol(hx, nullptr, 16));
            i += 2;
        } else if (in[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

static std::string XmlEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out.push_back(c);
    }
    return out;
}

// =========================================================================
// 1. Persistent UI Settings (Scale, Splitters, Folder Drop Mode)
// =========================================================================
UiSettings LoadUiSettings() {
    UiSettings s{};
    std::wstring path = noware::features::GetNoWareDataRoot() + L"\\ui_settings.ini";
    std::ifstream f{std::filesystem::path(path)};
    if (!f) return s;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "ui_scale") s.ui_scale = std::clamp(std::strtof(v.c_str(), nullptr), 0.75f, 1.75f);
        else if (k == "sidebar_width") s.sidebar_width = std::clamp(std::strtof(v.c_str(), nullptr), 180.0f, 460.0f);
        else if (k == "inspector_width") s.inspector_width = std::clamp(std::strtof(v.c_str(), nullptr), 200.0f, 480.0f);
        else if (k == "drop_folder_links") s.drop_folder_links = (v != "0" && v != "false");
    }
    return s;
}

bool SaveUiSettings(const UiSettings& s) {
    std::wstring root = noware::features::GetNoWareDataRoot();
    CreateDirectoryW(root.c_str(), nullptr);
    std::wstring path = root + L"\\ui_settings.ini";
    std::ofstream f{std::filesystem::path(path), std::ios::trunc};
    if (!f) return false;
    f << "ui_scale=" << std::clamp(s.ui_scale, 0.75f, 1.75f) << "\n";
    f << "sidebar_width=" << std::clamp(s.sidebar_width, 180.0f, 460.0f) << "\n";
    f << "inspector_width=" << std::clamp(s.inspector_width, 200.0f, 480.0f) << "\n";
    f << "drop_folder_links=" << (s.drop_folder_links ? 1 : 0) << "\n";
    return true;
}

// =========================================================================
// 2. Driverless FAT32 Virtual Share Drive Builder (MBR + FAT32 + LFN)
// =========================================================================
namespace {

struct Fat32Writer {
    std::vector<uint8_t> img;
    uint32_t part_lba = 2048;
    uint32_t part_sectors = 0;
    uint32_t res_sectors = 32;
    uint32_t sec_per_clus = 8; // 4 KB clusters
    uint32_t fat_sectors = 0;
    uint32_t fat1_lba = 0;
    uint32_t fat2_lba = 0;
    uint32_t data_lba = 0;
    uint32_t total_clusters = 0;
    uint32_t next_free_cluster = 3; // Cluster 2 = root dir

    bool Init(uint32_t size_mb) {
        if (size_mb < 36) size_mb = 36; // FAT32 requires >= 65525 clusters at 512B/sec, or >= ~33MB at 512B/clus
        // Use 1 sector/cluster (512B) for 36 MB -> ~71,000 clusters (strictly valid FAT32 >= 65525 clusters!)
        // Use 8 sectors/cluster (4KB) for >= 260 MB
        sec_per_clus = (size_mb >= 260) ? 8u : 1u;
        uint32_t total_sectors = size_mb * 2048u;
        img.assign((size_t)total_sectors * 512u, 0);
        part_lba = 2048;
        part_sectors = total_sectors - part_lba;

        // Calculate FAT size
        uint32_t est_clusters = (part_sectors - res_sectors) / sec_per_clus;
        fat_sectors = ((est_clusters + 2u) * 4u + 511u) / 512u;
        fat1_lba = part_lba + res_sectors;
        fat2_lba = fat1_lba + fat_sectors;
        data_lba = fat2_lba + fat_sectors;
        total_clusters = (part_sectors - res_sectors - 2u * fat_sectors) / sec_per_clus;

        // 1. Protective MBR partition entry #0 (Type 0x0C = FAT32 LBA)
        uint8_t* mbr = img.data();
        uint8_t* p0 = mbr + 446;
        p0[0] = 0x00; p0[1] = 0xFE; p0[2] = 0xFF; p0[3] = 0xFF;
        p0[4] = 0x0C; // FAT32 LBA
        p0[5] = 0xFE; p0[6] = 0xFF; p0[7] = 0xFF;
        std::memcpy(p0 + 8, &part_lba, 4);
        std::memcpy(p0 + 12, &part_sectors, 4);
        mbr[510] = 0x55; mbr[511] = 0xAA;

        // 2. FAT32 Boot Sector (VBR)
        uint8_t* bpb = img.data() + (size_t)part_lba * 512u;
        bpb[0] = 0xEB; bpb[1] = 0x58; bpb[2] = 0x90;
        std::memcpy(bpb + 3, "MSWIN4.1", 8);
        uint16_t bps = 512; std::memcpy(bpb + 11, &bps, 2);
        bpb[13] = (uint8_t)sec_per_clus;
        uint16_t rsv = (uint16_t)res_sectors; std::memcpy(bpb + 14, &rsv, 2);
        bpb[16] = 2; // 2 FATs
        bpb[21] = 0xF8; // Fixed disk
        uint16_t spt = 63, heads = 255;
        std::memcpy(bpb + 24, &spt, 2);
        std::memcpy(bpb + 26, &heads, 2);
        std::memcpy(bpb + 28, &part_lba, 4);
        std::memcpy(bpb + 32, &part_sectors, 4);
        std::memcpy(bpb + 36, &fat_sectors, 4);
        uint32_t root_clus = 2; std::memcpy(bpb + 44, &root_clus, 4);
        uint16_t fsinfo_sec = 1, bkup_sec = 6;
        std::memcpy(bpb + 48, &fsinfo_sec, 2);
        std::memcpy(bpb + 50, &bkup_sec, 2);
        bpb[64] = 0x80; bpb[66] = 0x29;
        uint32_t vol_id = 0x4E575348u; std::memcpy(bpb + 67, &vol_id, 4);
        std::memcpy(bpb + 71, "NOWARE SHAR", 11);
        std::memcpy(bpb + 82, "FAT32   ", 8);
        bpb[510] = 0x55; bpb[511] = 0xAA;
        // Backup boot sector at sector 6
        std::memcpy(img.data() + (size_t)(part_lba + 6) * 512u, bpb, 512);

        // 3. FSInfo sector
        uint8_t* fsi = img.data() + (size_t)(part_lba + 1) * 512u;
        uint32_t sig1 = 0x41615252u, sig2 = 0x61417272u, sig3 = 0xAA550000u;
        uint32_t free_cnt = total_clusters - 1, nxt = 3;
        std::memcpy(fsi + 0, &sig1, 4);
        std::memcpy(fsi + 484, &sig2, 4);
        std::memcpy(fsi + 488, &free_cnt, 4);
        std::memcpy(fsi + 492, &nxt, 4);
        std::memcpy(fsi + 508, &sig3, 4);

        // 4. Initialize FAT entries 0, 1, 2 (root dir = EOC)
        SetFat(0, 0x0FFFFFF8u);
        SetFat(1, 0x0FFFFFFFu);
        SetFat(2, 0x0FFFFFFFu);

        // Root volume label entry
        uint8_t* root = ClusterPtr(2);
        std::memcpy(root, "NOWARE SHAR", 11);
        root[11] = 0x08; // ATTR_VOLUME_ID
        return true;
    }

    uint8_t* ClusterPtr(uint32_t clus) {
        return img.data() + (size_t)(data_lba + (clus - 2u) * sec_per_clus) * 512u;
    }

    uint32_t ClusterBytes() const { return sec_per_clus * 512u; }

    void SetFat(uint32_t clus, uint32_t val) {
        uint32_t v = val & 0x0FFFFFFFu;
        std::memcpy(img.data() + (size_t)fat1_lba * 512u + (size_t)clus * 4u, &v, 4);
        std::memcpy(img.data() + (size_t)fat2_lba * 512u + (size_t)clus * 4u, &v, 4);
    }

    uint32_t GetFat(uint32_t clus) const {
        uint32_t v = 0;
        std::memcpy(&v, img.data() + (size_t)fat1_lba * 512u + (size_t)clus * 4u, 4);
        return v & 0x0FFFFFFFu;
    }

    uint32_t AllocChain(uint32_t num_clusters) {
        if (num_clusters == 0) return 0;
        if (next_free_cluster + num_clusters >= total_clusters + 2u) return 0;
        uint32_t first = next_free_cluster;
        for (uint32_t i = 0; i < num_clusters; ++i) {
            uint32_t c = first + i;
            SetFat(c, (i + 1u < num_clusters) ? (c + 1u) : 0x0FFFFFFFu);
        }
        next_free_cluster += num_clusters;
        return first;
    }

    static uint8_t LfnChecksum(const uint8_t sfn[11]) {
        uint8_t sum = 0;
        for (int i = 0; i < 11; ++i) sum = (uint8_t)(((sum & 1) ? 0x80 : 0) + (sum >> 1) + sfn[i]);
        return sum;
    }

    static void MakeShortName(const std::wstring& wname, uint32_t seq, uint8_t out[11]) {
        std::memset(out, ' ', 11);
        std::string s = WideToUtf8(wname);
        size_t dot = s.find_last_of('.');
        std::string base = (dot != std::string::npos) ? s.substr(0, dot) : s;
        std::string ext  = (dot != std::string::npos) ? s.substr(dot + 1) : "";
        auto clean = [](const std::string& in) {
            std::string r;
            for (unsigned char c : in) {
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') r.push_back((char)c);
                else if (c >= 'a' && c <= 'z') r.push_back((char)(c - 'a' + 'A'));
            }
            return r;
        };
        std::string cb = clean(base), ce = clean(ext);
        if (cb.empty()) cb = "FILE";
        char num[16]{};
        std::snprintf(num, sizeof(num), "~%u", (seq % 99u) + 1u);
        size_t nlen = std::strlen(num);
        std::string b8 = (cb.size() <= 8 && s.size() <= 12 && cb.size() == base.size())
            ? cb
            : (cb.substr(0, 8 - nlen) + num);
        for (size_t i = 0; i < std::min<size_t>(8, b8.size()); ++i) out[i] = (uint8_t)b8[i];
        for (size_t i = 0; i < std::min<size_t>(3, ce.size()); ++i) out[8 + i] = (uint8_t)ce[i];
    }

    bool AppendDirEntries(uint32_t dir_clus, const std::vector<uint8_t>& entries) {
        uint32_t need = (uint32_t)entries.size();
        uint32_t cur = dir_clus;
        uint32_t cb = ClusterBytes();
        uint32_t written = 0;
        while (written < need) {
            uint8_t* ptr = ClusterPtr(cur);
            for (uint32_t off = 0; off < cb && written < need; off += 32) {
                if (ptr[off] == 0x00) {
                    std::memcpy(ptr + off, entries.data() + written, 32);
                    written += 32;
                }
            }
            if (written < need) {
                uint32_t nxt = GetFat(cur);
                if (nxt >= 0x0FFFFFF8u) {
                    uint32_t nc = AllocChain(1);
                    if (!nc) return false;
                    SetFat(cur, nc);
                    cur = nc;
                } else {
                    cur = nxt;
                }
            }
        }
        return true;
    }

    bool AddEntry(uint32_t dir_clus, const std::wstring& name, uint8_t attr, uint32_t first_clus, uint32_t file_size, uint32_t seq) {
        uint8_t sfn[11]{};
        MakeShortName(name, seq, sfn);
        uint8_t cksum = LfnChecksum(sfn);
        size_t lfn_cnt = (name.size() + 12) / 13;
        std::vector<uint8_t> ents((lfn_cnt + 1) * 32, 0);

        for (size_t i = 0; i < lfn_cnt; ++i) {
            size_t ord = lfn_cnt - i; // Reverse order in directory
            uint8_t* e = ents.data() + i * 32;
            e[0] = (uint8_t)(ord | (i == 0 ? 0x40 : 0));
            e[11] = 0x0F; // ATTR_LONG_NAME
            e[13] = cksum;
            size_t base = (ord - 1) * 13;
            auto put_ch = [&](size_t idx, size_t off) {
                uint16_t ch = 0xFFFF;
                if (base + idx < name.size()) ch = (uint16_t)name[base + idx];
                else if (base + idx == name.size()) ch = 0x0000;
                std::memcpy(e + off, &ch, 2);
            };
            for (int k = 0; k < 5; ++k) put_ch(k, 1 + k * 2);
            for (int k = 0; k < 6; ++k) put_ch(5 + k, 14 + k * 2);
            for (int k = 0; k < 2; ++k) put_ch(11 + k, 28 + k * 2);
        }

        uint8_t* d = ents.data() + lfn_cnt * 32;
        std::memcpy(d, sfn, 11);
        d[11] = attr;
        uint16_t hi = (uint16_t)((first_clus >> 16) & 0xFFFFu);
        uint16_t lo = (uint16_t)(first_clus & 0xFFFFu);
        std::memcpy(d + 20, &hi, 2);
        std::memcpy(d + 26, &lo, 2);
        std::memcpy(d + 28, &file_size, 4);
        return AppendDirEntries(dir_clus, ents);
    }

    uint32_t CreateSubdir(uint32_t parent_clus, const std::wstring& name, bool read_only, uint32_t seq) {
        uint32_t c = AllocChain(1);
        if (!c) return 0;
        uint8_t* p = ClusterPtr(c);
        std::memset(p, ' ', 11); p[0] = '.'; p[11] = 0x10;
        uint16_t hi = (uint16_t)(c >> 16), lo = (uint16_t)(c & 0xFFFF);
        std::memcpy(p + 20, &hi, 2); std::memcpy(p + 26, &lo, 2);
        uint8_t* p2 = p + 32;
        std::memset(p2, ' ', 11); p2[0] = '.'; p2[1] = '.'; p2[11] = 0x10;
        uint32_t pp = (parent_clus == 2) ? 0u : parent_clus;
        uint16_t phi = (uint16_t)(pp >> 16), plo = (uint16_t)(pp & 0xFFFF);
        std::memcpy(p2 + 20, &phi, 2); std::memcpy(p2 + 26, &plo, 2);
        if (!AddEntry(parent_clus, name, (uint8_t)(0x10 | (read_only ? 0x01 : 0x00)), c, 0, seq)) return 0;
        return c;
    }

    bool WriteFileData(uint32_t dir_clus, const std::wstring& name, const uint8_t* data, uint32_t sz, bool read_only, uint32_t seq) {
        uint32_t cb = ClusterBytes();
        uint32_t clus_need = (sz + cb - 1u) / cb;
        uint32_t first = clus_need ? AllocChain(clus_need) : 0;
        if (clus_need && !first) return false;
        if (sz > 0) {
            std::memcpy(ClusterPtr(first), data, sz);
        }
        return AddEntry(dir_clus, name, (uint8_t)(0x20 | (read_only ? 0x01 : 0x00)), first, sz, seq);
    }

    void PackHostDir(uint32_t dir_clus, const std::wstring& host_dir, bool read_only, uint32_t& seq, uint32_t& count, int depth) {
        if (depth > 4) return;
        WIN32_FIND_DATAW fd{};
        HANDLE hf = FindFirstFileW((host_dir + L"\\*").c_str(), &fd);
        if (hf == INVALID_HANDLE_VALUE) return;
        do {
            std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            std::wstring full = host_dir + L"\\" + n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                uint32_t sub = CreateSubdir(dir_clus, n, read_only, ++seq);
                if (sub) PackHostDir(sub, full, read_only, seq, count, depth + 1);
            } else {
                uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                if (fsz <= 16ULL * 1024 * 1024) { // Cap single auto-packed file at 16 MB (larger files use WebDAV)
                    std::ifstream in{std::filesystem::path(full), std::ios::binary};
                    if (in) {
                        std::vector<uint8_t> buf((size_t)fsz);
                        if (fsz > 0) in.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)fsz);
                        if (WriteFileData(dir_clus, n, buf.data(), (uint32_t)buf.size(), read_only, ++seq)) {
                            count++;
                        }
                    }
                }
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
};

} // namespace

bool BuildFat32ShareImage(
    const std::wstring& out_img_path,
    const std::wstring& vm_share_dir,
    const std::vector<LinkedFolder>& linked_folders,
    const std::wstring& guest_agent_exe_path,
    uint32_t size_mb,
    uint32_t* out_file_count,
    std::string* err)
{
    Fat32Writer fat;
    if (!fat.Init(size_mb)) {
        if (err) *err = "Failed to initialize FAT32 volume";
        return false;
    }

    uint32_t seq = 1, count = 0;

    // 1. Add helpful README + Auto-Map Scripts for Windows, macOS & Linux right on the drive!
    const std::string readme =
        "NoWare Workstation - Auto-Mapped Shared Drive (Windows, macOS & Linux)\r\n"
        "======================================================================\r\n"
        "1. Files & linked folders appear directly on this drive with ZERO drivers.\r\n"
        "2. Windows: Run NoWare_Mount_Share.cmd (or noware-guest-agent.exe) to auto-map\r\n"
        "   live R/W drive Z: -> http://10.0.2.2:8088 + seamless mouse & clipboard!\r\n"
        "3. macOS:   Double-click noware-mount-macos.command to auto-mount\r\n"
        "   /Volumes/NoWareShare via WebDAV (http://10.0.2.2:8088) in Finder!\r\n"
        "4. Linux:   Run ./noware-mount-linux.sh to mount /mnt/noware (VirtIO-FS / WebDAV).\r\n";
    fat.WriteFileData(2, L"README_NOWARE_SHARE.txt",
                      reinterpret_cast<const uint8_t*>(readme.data()), (uint32_t)readme.size(), true, ++seq);
    count++;

    const std::string win_cmd =
        "@echo off\r\n"
        "echo [NoWare] Auto-mapping live R/W Shared Drive Z: -> http://10.0.2.2:8088 ...\r\n"
        "net start WebClient >nul 2>&1\r\n"
        "net use Z: http://10.0.2.2:8088 /persistent:no >nul 2>&1\r\n"
        "if exist \"%~dp0noware-guest-agent.exe\" start \"\" \"%~dp0noware-guest-agent.exe\"\r\n"
        "echo [NoWare] Done! Shared folders are available on this drive and Z:\\.\r\n";
    fat.WriteFileData(2, L"NoWare_Mount_Share.cmd",
                      reinterpret_cast<const uint8_t*>(win_cmd.data()), (uint32_t)win_cmd.size(), true, ++seq);
    count++;

    const std::string mac_cmd =
        "#!/bin/bash\n"
        "echo '[NoWare macOS] Auto-mounting live Shared Drive -> /Volumes/NoWareShare ...'\n"
        "mkdir -p /Volumes/NoWareShare \"$HOME/Desktop/NoWare Shared\" 2>/dev/null || true\n"
        "osascript -e 'mount volume \"http://10.0.2.2:8088\"' 2>/dev/null || mount_webdav -i http://10.0.2.2:8088 /Volumes/NoWareShare\n"
        "open /Volumes/NoWareShare 2>/dev/null || open http://10.0.2.2:8088\n"
        "echo '[NoWare macOS] Starting live clipboard & Desktop drag-and-drop sync (Ctrl+C to stop)...'\n"
        "LAST_CLIP=''; LAST_DROP='0'; LAST_HOST_SEQ='0'\n"
        "while true; do\n"
        "  CUR=$(pbpaste 2>/dev/null)\n"
        "  if [ \"$CUR\" != \"$LAST_CLIP\" ] && [ -n \"$CUR\" ]; then\n"
        "    LAST_CLIP=\"$CUR\"; printf '%s' \"$CUR\" | curl -sS -X POST --data-binary @- http://10.0.2.2:8088/api/clipboard >/dev/null 2>&1\n"
        "  else\n"
        "    RESP=$(curl -sS --max-time 1 http://10.0.2.2:8088/api/clipboard 2>/dev/null)\n"
        "    SEQ=$(printf '%s' \"$RESP\" | head -n1)\n"
        "    if [ -n \"$SEQ\" ] && [ \"$SEQ\" != \"$LAST_HOST_SEQ\" ] && [ \"$SEQ\" != \"0\" ]; then\n"
        "      LAST_HOST_SEQ=\"$SEQ\"; TXT=$(printf '%s' \"$RESP\" | tail -n +2)\n"
        "      printf '%s' \"$TXT\" | pbcopy; LAST_CLIP=\"$TXT\"\n"
        "    fi\n"
        "  fi\n"
        "  DR=$(curl -sS --max-time 1 http://10.0.2.2:8088/api/drop 2>/dev/null)\n"
        "  DSEQ=$(printf '%s' \"$DR\" | head -n1); DF=$(printf '%s' \"$DR\" | tail -n +2 | tr -d '\\r\\n')\n"
        "  if [ -n \"$DSEQ\" ] && [ \"$DSEQ\" != \"$LAST_DROP\" ] && [ -n \"$DF\" ]; then\n"
        "    LAST_DROP=\"$DSEQ\"; curl -sS \"http://10.0.2.2:8088/files/$DF\" -o \"$HOME/Desktop/NoWare Shared/$DF\" 2>/dev/null\n"
        "  fi\n"
        "  sleep 1\n"
        "done\n";
    fat.WriteFileData(2, L"noware-mount-macos.command",
                      reinterpret_cast<const uint8_t*>(mac_cmd.data()), (uint32_t)mac_cmd.size(), true, ++seq);
    count++;

    const std::string lin_sh =
        "#!/bin/sh\n"
        "mkdir -p /mnt/noware\n"
        "mount -t virtiofs noware-share /mnt/noware 2>/dev/null && echo 'Mounted VirtIO-FS at /mnt/noware' && exit 0\n"
        "mount -t davfs http://10.0.2.2:8088 /mnt/noware 2>/dev/null && echo 'Mounted WebDAV at /mnt/noware' && exit 0\n"
        "echo 'Browse shared files at http://10.0.2.2:8088 or on this FAT32 drive.'\n";
    fat.WriteFileData(2, L"noware-mount-linux.sh",
                      reinterpret_cast<const uint8_t*>(lin_sh.data()), (uint32_t)lin_sh.size(), true, ++seq);
    count++;

    // 2. Bundle noware-guest-agent.exe if present on host
    if (!guest_agent_exe_path.empty()) {
        std::ifstream ag{std::filesystem::path(guest_agent_exe_path), std::ios::binary | std::ios::ate};
        if (ag) {
            auto sz = ag.tellg();
            if (sz > 0 && sz < 8 * 1024 * 1024) {
                ag.seekg(0);
                std::vector<uint8_t> buf((size_t)sz);
                ag.read(reinterpret_cast<char*>(buf.data()), sz);
                if (fat.WriteFileData(2, L"noware-guest-agent.exe", buf.data(), (uint32_t)buf.size(), true, ++seq)) {
                    count++;
                }
            }
        }
    }

    // 3. Pack VM's isolated share directory into root
    if (!vm_share_dir.empty()) {
        fat.PackHostDir(2, vm_share_dir, false, seq, count, 0);
    }

    // 4. Pack each auto-mounted Linked Host Folder into its own named subdirectory
    for (const auto& lf : linked_folders) {
        if (!lf.auto_mount || lf.host_path.empty()) continue;
        std::wstring dname = Utf8ToWide(lf.name.empty() ? "SharedFolder" : lf.name);
        uint32_t sub = fat.CreateSubdir(2, dname, lf.read_only, ++seq);
        if (sub) {
            fat.PackHostDir(sub, lf.host_path, lf.read_only, seq, count, 0);
        }
    }

    // Update FSInfo free cluster count
    uint32_t free_cnt = (fat.total_clusters > (fat.next_free_cluster - 2u))
        ? (fat.total_clusters - (fat.next_free_cluster - 2u)) : 0u;
    uint8_t* fsi = fat.img.data() + (size_t)(fat.part_lba + 1) * 512u;
    std::memcpy(fsi + 488, &free_cnt, 4);
    std::memcpy(fsi + 492, &fat.next_free_cluster, 4);

    // Write image file to disk
    std::ofstream out{std::filesystem::path(out_img_path), std::ios::binary | std::ios::trunc};
    if (!out) {
        if (err) *err = "Cannot create FAT32 share image file";
        return false;
    }
    out.write(reinterpret_cast<const char*>(fat.img.data()), (std::streamsize)fat.img.size());
    if (!out.good()) {
        if (err) *err = "Failed writing FAT32 share image";
        return false;
    }
    if (out_file_count) *out_file_count = count;
    return true;
}

static std::string Base64EncodeBytes(const uint8_t* data, size_t len) {
    static const char* kTbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)data[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)data[i + 1]) << 8;
        if (i + 2 < len) v |= (uint32_t)data[i + 2];
        out.push_back(kTbl[(v >> 18) & 63]);
        out.push_back(kTbl[(v >> 12) & 63]);
        out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 63] : '=');
        out.push_back((i + 2 < len) ? kTbl[v & 63] : '=');
    }
    return out;
}

static void PutBE32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void PutBE64(uint8_t* p, uint64_t v) {
    PutBE32(p, (uint32_t)(v >> 32)); PutBE32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

bool BuildMacOsDmgShareImage(
    const std::wstring& out_dmg_path,
    const std::wstring& vm_share_dir,
    const std::vector<LinkedFolder>& linked_folders,
    const std::wstring& guest_agent_exe_path,
    uint32_t size_mb,
    uint32_t* out_file_count,
    std::string* err)
{
    std::wstring tmp_fat = out_dmg_path + L".tmpfat";
    if (!BuildFat32ShareImage(tmp_fat, vm_share_dir, linked_folders, guest_agent_exe_path, size_mb, out_file_count, err)) {
        return false;
    }
    std::ifstream in{std::filesystem::path(tmp_fat), std::ios::binary | std::ios::ate};
    if (!in) { DeleteFileW(tmp_fat.c_str()); if (err) *err = "Cannot read temp FAT32 image"; return false; }
    uint64_t data_len = (uint64_t)in.tellg();
    uint64_t total_sectors = data_len / 512ULL;
    in.seekg(0);
    std::vector<uint8_t> raw((size_t)data_len);
    if (data_len > 0) in.read(reinterpret_cast<char*>(raw.data()), (std::streamsize)data_len);
    in.close();
    DeleteFileW(tmp_fat.c_str());

    // Build Apple UDIF 'mish' blkx table (204-byte header + 2 40-byte chunk entries: raw data + 0xFFFFFFFF terminator)
    std::vector<uint8_t> mish(204 + 2 * 40, 0);
    std::memcpy(mish.data(), "mish", 4);
    PutBE32(mish.data() + 4, 1);                  // version = 1
    PutBE64(mish.data() + 8, 0);                  // sector_start = 0
    PutBE64(mish.data() + 16, total_sectors);     // sector_count
    PutBE64(mish.data() + 24, 0);                 // data_offset = 0
    PutBE32(mish.data() + 200, 2);                // chunk_count = 2
    // Entry 0: Raw uncompressed chunk (type=0x00000001)
    uint8_t* e0 = mish.data() + 204;
    PutBE32(e0 + 0, 0x00000001u);
    PutBE64(e0 + 8, 0);
    PutBE64(e0 + 16, total_sectors);
    PutBE64(e0 + 24, 0);
    PutBE64(e0 + 32, data_len);
    // Entry 1: End-of-table marker (type=0xFFFFFFFF)
    uint8_t* e1 = mish.data() + 244;
    PutBE32(e1 + 0, 0xFFFFFFFFu);

    std::string b64 = Base64EncodeBytes(mish.data(), mish.size());
    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict><key>resource-fork</key><dict><key>blkx</key><array>\n"
        "<dict><key>Name</key><string>NoWare Shared Drive (FAT32)</string><key>Data</key><data>" + b64 + "</data></dict>\n"
        "</array></dict></dict></plist>\n";

    // Build authentic 512-byte Apple UDIF 'koly' trailer
    uint8_t koly[512]{};
    std::memcpy(koly, "koly", 4);
    PutBE32(koly + 4, 4);                // version = 4
    PutBE32(koly + 8, 512);              // header_size = 512
    PutBE32(koly + 12, 1);               // flags = 1 (flattened)
    PutBE64(koly + 24, 0);               // data_fork_offset = 0
    PutBE64(koly + 32, data_len);        // data_fork_length
    PutBE64(koly + 216, data_len);       // xml_offset
    PutBE64(koly + 224, xml.size());     // xml_length
    PutBE64(koly + 492, total_sectors);  // sector_count

    std::ofstream out{std::filesystem::path(out_dmg_path), std::ios::binary | std::ios::trunc};
    if (!out) { if (err) *err = "Cannot create macOS UDIF .dmg file"; return false; }
    out.write(reinterpret_cast<const char*>(raw.data()), (std::streamsize)raw.size());
    out.write(xml.data(), (std::streamsize)xml.size());
    out.write(reinterpret_cast<const char*>(koly), 512);
    if (!out.good()) { if (err) *err = "Failed writing macOS UDIF .dmg file"; return false; }
    return true;
}

// =========================================================================
// 3. Built-in HTTP + WebDAV (RFC 4918) + Guest Agent Bridge Server
// =========================================================================
bool SharedBridgeServer::Start(uint16_t port) {
    if (running_.load()) return true;
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return false;
    int opt = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        closesocket(ls);
        return false;
    }
    if (listen(ls, 16) != 0) {
        closesocket(ls);
        return false;
    }
    port_ = port;
    listen_sock_ = (uintptr_t)ls;
    running_.store(true);
    thread_ = std::thread([this]() { ListenLoop(); });
    return true;
}

void SharedBridgeServer::Stop() {
    if (!running_.exchange(false)) return;
    if (listen_sock_ != ~uintptr_t(0)) {
        closesocket((SOCKET)listen_sock_);
        listen_sock_ = ~uintptr_t(0);
    }
    if (thread_.joinable()) thread_.join();
}

void SharedBridgeServer::SetActiveVmShare(const std::wstring& vm_share_dir, const std::vector<LinkedFolder>& linked_folders) {
    std::lock_guard<std::mutex> lk(mtx_);
    share_dir_ = vm_share_dir;
    linked_ = linked_folders;
}

void SharedBridgeServer::PushMouse(uint16_t abs_x, uint16_t abs_y, uint8_t buttons, int wheel) {
    std::lock_guard<std::mutex> lk(mtx_);
    mouse_x_ = abs_x;
    mouse_y_ = abs_y;
    mouse_btns_ = buttons;
    mouse_wheel_ = wheel;
    mouse_seq_++;
}

void SharedBridgeServer::SetHostClipboard(const std::string& utf8) {
    std::lock_guard<std::mutex> lk(mtx_);
    clip_text_ = utf8;
    clip_seq_++;
}

void SharedBridgeServer::SetOnGuestClipboardCallback(std::function<void(const std::string&)> cb) {
    std::lock_guard<std::mutex> lk(mtx_);
    on_guest_clip_ = std::move(cb);
}

void SharedBridgeServer::SetDragDropPolicy(noware::dnd::DndPolicy policy) {
    dnd_queue_.SetPolicy(policy);
}

noware::dnd::DndPolicy SharedBridgeServer::GetDragDropPolicy() const {
    return dnd_queue_.Policy();
}

uint64_t SharedBridgeServer::QueueHostToGuestDrop(const std::string& rel_path, bool is_dir, uint64_t size_bytes) {
    uint64_t seq = dnd_queue_.Enqueue(noware::dnd::DndDirection::HostToGuest, rel_path, is_dir, size_bytes);
    if (seq > 0 && !is_dir) {
        std::lock_guard<std::mutex> lk(mtx_);
        drop_filename_ = noware::dnd::SanitizeRelPath(rel_path);
        drop_seq_ = seq;
    }
    return seq;
}

void SharedBridgeServer::NotifyFileDropped(const std::string& filename) {
    QueueHostToGuestDrop(filename, false, 0);
}

void SharedBridgeServer::SetOnGuestFileDroppedCallback(
    std::function<void(const noware::dnd::DndItem&, const std::wstring&)> cb) {
    std::lock_guard<std::mutex> lk(mtx_);
    on_guest_drop_ = std::move(cb);
}

std::vector<noware::dnd::DndItem> SharedBridgeServer::PollGuestToHostDrops(uint64_t since_seq) const {
    return dnd_queue_.PollSince(noware::dnd::DndDirection::GuestToHost, since_seq);
}

std::wstring SharedBridgeServer::ResolveSharedPath(const std::string& rel_url, bool* out_read_only) {
    if (out_read_only) *out_read_only = false;
    std::string rel = noware::dnd::SanitizeRelPath(noware::dnd::UrlDecodePath(rel_url));
    if (rel.empty()) return {};

    std::lock_guard<std::mutex> lk(mtx_);
    // Check if first segment matches a LinkedFolder name
    size_t sl = rel.find('/');
    std::string head = (sl == std::string::npos) ? rel : rel.substr(0, sl);
    std::string tail = (sl == std::string::npos) ? "" : rel.substr(sl + 1);
    for (const auto& lf : linked_) {
        if (!lf.name.empty() && _stricmp(lf.name.c_str(), head.c_str()) == 0) {
            if (out_read_only) *out_read_only = lf.read_only;
            std::wstring p = lf.host_path;
            if (!tail.empty()) {
                std::wstring wt = Utf8ToWide(tail);
                std::replace(wt.begin(), wt.end(), L'/', L'\\');
                p += L"\\" + wt;
            }
            return p;
        }
    }
    if (share_dir_.empty()) return {};
    std::wstring p = share_dir_;
    if (!rel.empty()) {
        std::wstring wr = Utf8ToWide(rel);
        std::replace(wr.begin(), wr.end(), L'/', L'\\');
        p += L"\\" + wr;
    }
    return p;
}

void SharedBridgeServer::ListenLoop() {
    while (running_.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET((SOCKET)listen_sock_, &fds);
        timeval tv{ 0, 200000 };
        int sel = select(0, &fds, nullptr, nullptr, &tv);
        if (sel <= 0) continue;
        SOCKET cs = accept((SOCKET)listen_sock_, nullptr, nullptr);
        if (cs != INVALID_SOCKET) {
            HandleClient((uintptr_t)cs);
            closesocket(cs);
        }
    }
}

void SharedBridgeServer::HandleClient(uintptr_t client_sock) {
    SOCKET cs = (SOCKET)client_sock;
    DWORD tv = 3000;
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    std::string req;
    char buf[8192];
    int n = recv(cs, buf, sizeof(buf), 0);
    if (n <= 0) return;
    req.append(buf, n);

    size_t hdr_end = req.find("\r\n\r\n");
    if (hdr_end == std::string::npos) return;
    std::string hdrs = req.substr(0, hdr_end);
    std::string body = req.substr(hdr_end + 4);

    // Read remaining Content-Length bytes if any (up to 64 MiB for dragged files)
    size_t cl_pos = hdrs.find("Content-Length:");
    if (cl_pos == std::string::npos) cl_pos = hdrs.find("content-length:");
    if (cl_pos != std::string::npos) {
        size_t cl = (size_t)std::strtoull(hdrs.c_str() + cl_pos + 15, nullptr, 10);
        while (body.size() < cl && body.size() < 64 * 1024 * 1024) {
            int r = recv(cs, buf, sizeof(buf), 0);
            if (r <= 0) break;
            body.append(buf, r);
        }
    }

    std::istringstream iss(hdrs);
    std::string method, full_target;
    iss >> method >> full_target;
    std::string target = full_target;
    std::string query;
    size_t qpos = full_target.find('?');
    if (qpos != std::string::npos) {
        target = full_target.substr(0, qpos);
        query = full_target.substr(qpos + 1);
    }

    auto query_param = [&](const std::string& key) -> std::string {
        size_t p = 0;
        while (p < query.size()) {
            size_t amp = query.find('&', p);
            if (amp == std::string::npos) amp = query.size();
            size_t eq = query.find('=', p);
            if (eq != std::string::npos && eq < amp && query.substr(p, eq - p) == key) {
                return query.substr(eq + 1, amp - (eq + 1));
            }
            p = amp + 1;
        }
        return {};
    };

    auto send_resp = [&](int code, const char* status, const char* ctype, const std::string& payload, const char* extra_hdr = "") {
        std::ostringstream oss;
        oss << "HTTP/1.1 " << code << " " << status << "\r\n"
            << "Content-Type: " << ctype << "\r\n"
            << "Content-Length: " << payload.size() << "\r\n"
            << "DAV: 1, 2\r\n"
            << "Allow: OPTIONS, GET, HEAD, PUT, POST, DELETE, PROPFIND, MKCOL\r\n"
            << extra_hdr
            << "Connection: close\r\n\r\n";
        std::string h = oss.str();
        send(cs, h.data(), (int)h.size(), 0);
        if (!payload.empty() && method != "HEAD") send(cs, payload.data(), (int)payload.size(), 0);
    };

    if (method == "OPTIONS") {
        send_resp(200, "OK", "text/plain", "");
        return;
    }

    // 1. Guest Agent REST Endpoints
    if (target == "/api/ping") {
        send_resp(200, "OK", "text/plain", "NoWare-Bridge-OK");
        return;
    }
    if (target == "/api/mouse") {
        std::lock_guard<std::mutex> lk(mtx_);
        char line[128]{};
        std::snprintf(line, sizeof(line), "%llu %u %u %u %d",
                      (unsigned long long)mouse_seq_, (unsigned)mouse_x_, (unsigned)mouse_y_,
                      (unsigned)mouse_btns_, mouse_wheel_);
        mouse_wheel_ = 0;
        send_resp(200, "OK", "text/plain", line);
        return;
    }
    if (target == "/api/clipboard") {
        if (method == "POST") {
            std::function<void(const std::string&)> cb;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                clip_text_ = body;
                clip_seq_++;
                cb = on_guest_clip_;
            }
            if (cb) cb(body);
            send_resp(200, "OK", "text/plain", "OK");
        } else {
            std::lock_guard<std::mutex> lk(mtx_);
            send_resp(200, "OK", "text/plain; charset=utf-8", std::to_string(clip_seq_) + "\n" + clip_text_);
        }
        return;
    }
    if (target == "/api/dnd/mode") {
        send_resp(200, "OK", "text/plain; charset=utf-8", noware::dnd::PolicyName(dnd_queue_.Policy()));
        return;
    }
    if (target == "/api/dnd/host-to-guest") {
        if (!dnd_queue_.Allows(noware::dnd::DndDirection::HostToGuest)) {
            send_resp(403, "Forbidden", "text/plain", "Host -> Guest drag-and-drop disabled");
            return;
        }
        uint64_t since = std::strtoull(query_param("since").c_str(), nullptr, 10);
        auto items = dnd_queue_.PollSince(noware::dnd::DndDirection::HostToGuest, since);
        send_resp(200, "OK", "text/plain; charset=utf-8", noware::dnd::SerializeItems(items));
        return;
    }
    if (target == "/api/dnd/guest-to-host") {
        if (method == "POST") {
            if (!dnd_queue_.Allows(noware::dnd::DndDirection::GuestToHost)) {
                send_resp(403, "Forbidden", "text/plain", "Guest -> Host drag-and-drop disabled");
                return;
            }
            std::string raw_path = noware::dnd::UrlDecodePath(query_param("path"));
            bool is_dir = (query_param("dir") == "1" || query_param("dir") == "true");
            std::wstring sdir;
            std::function<void(const noware::dnd::DndItem&, const std::wstring&)> cb;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                sdir = share_dir_;
                cb = on_guest_drop_;
            }
            if (sdir.empty()) {
                send_resp(503, "Service Unavailable", "text/plain", "No active VM share directory");
                return;
            }
            std::filesystem::path host_path;
            noware::dnd::DndItem item;
            std::string err;
            if (!noware::dnd::StageGuestPayloadToHost(
                    raw_path, is_dir, body.data(), body.size(),
                    std::filesystem::path(sdir), dnd_queue_, &host_path, &item, &err)) {
                send_resp(400, "Bad Request", "text/plain", err.empty() ? "Invalid guest drop" : err);
                return;
            }
            if (cb) cb(item, host_path.wstring());
            send_resp(201, "Created", "text/plain; charset=utf-8",
                      std::to_string(item.seq) + "\t" + noware::dnd::UrlEncodePath(item.rel_path));
            return;
        }
        uint64_t since = std::strtoull(query_param("since").c_str(), nullptr, 10);
        auto items = dnd_queue_.PollSince(noware::dnd::DndDirection::GuestToHost, since);
        send_resp(200, "OK", "text/plain; charset=utf-8", noware::dnd::SerializeItems(items));
        return;
    }
    if (target == "/api/drop") {
        if (!dnd_queue_.Allows(noware::dnd::DndDirection::HostToGuest)) {
            send_resp(200, "OK", "text/plain; charset=utf-8", "0\n");
            return;
        }
        std::lock_guard<std::mutex> lk(mtx_);
        send_resp(200, "OK", "text/plain; charset=utf-8", std::to_string(drop_seq_) + "\n" + drop_filename_);
        return;
    }

    // 2. WebDAV PROPFIND (RFC 4918 — allows Windows `net use Z: http://10.0.2.2:8088`!)
    if (method == "PROPFIND") {
        std::ostringstream xml;
        xml << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            << "<D:multistatus xmlns:D=\"DAV:\">\n"
            << "  <D:response><D:href>" << XmlEscape(target) << "</D:href><D:propstat><D:prop>"
            << "<D:resourcetype><D:collection/></D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>\n";

        std::wstring sdir;
        std::vector<LinkedFolder> lfs;
        { std::lock_guard<std::mutex> lk(mtx_); sdir = share_dir_; lfs = linked_; }

        if (target == "/" || target == "/files" || target == "/files/") {
            for (const auto& lf : lfs) {
                xml << "  <D:response><D:href>/files/" << XmlEscape(lf.name) << "/</D:href><D:propstat><D:prop>"
                    << "<D:displayname>" << XmlEscape(lf.name) << "</D:displayname>"
                    << "<D:resourcetype><D:collection/></D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>\n";
            }
            if (!sdir.empty()) {
                WIN32_FIND_DATAW fd{};
                HANDLE hf = FindFirstFileW((sdir + L"\\*").c_str(), &fd);
                if (hf != INVALID_HANDLE_VALUE) {
                    do {
                        std::wstring wn = fd.cFileName;
                        if (wn == L"." || wn == L"..") continue;
                        std::string n8 = WideToUtf8(wn);
                        bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                        uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                        xml << "  <D:response><D:href>/files/" << XmlEscape(n8) << (is_dir ? "/" : "") << "</D:href><D:propstat><D:prop>"
                            << "<D:displayname>" << XmlEscape(n8) << "</D:displayname>"
                            << (is_dir ? "<D:resourcetype><D:collection/></D:resourcetype>"
                                       : ("<D:resourcetype/><D:getcontentlength>" + std::to_string(sz) + "</D:getcontentlength>"))
                            << "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>\n";
                    } while (FindNextFileW(hf, &fd));
                    FindClose(hf);
                }
            }
        }
        xml << "</D:multistatus>\n";
        send_resp(207, "Multi-Status", "application/xml; charset=utf-8", xml.str());
        return;
    }

    // 3. File operations under /files/<path>
    if (target.rfind("/files/", 0) == 0) {
        std::string rel = target.substr(7);
        bool ro = false;
        std::wstring fpath = ResolveSharedPath(rel, &ro);
        if (fpath.empty()) { send_resp(403, "Forbidden", "text/plain", "Invalid path"); return; }

        if (method == "PUT") {
            if (ro) { send_resp(403, "Forbidden", "text/plain", "Shared folder is Read-Only"); return; }
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(fpath).parent_path(), ec);
            std::ofstream out{std::filesystem::path(fpath), std::ios::binary | std::ios::trunc};
            if (!out) { send_resp(500, "Error", "text/plain", "Cannot write file"); return; }
            if (!body.empty()) out.write(body.data(), (std::streamsize)body.size());
            send_resp(201, "Created", "text/plain", "Saved");
            return;
        }
        if (method == "MKCOL") {
            if (ro) { send_resp(403, "Forbidden", "text/plain", "Read-Only"); return; }
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(fpath), ec);
            send_resp(201, "Created", "text/plain", "Created");
            return;
        }
        if (method == "DELETE") {
            if (ro) { send_resp(403, "Forbidden", "text/plain", "Read-Only"); return; }
            DeleteFileW(fpath.c_str());
            send_resp(204, "No Content", "text/plain", "");
            return;
        }
        // GET / HEAD file
        std::ifstream in{std::filesystem::path(fpath), std::ios::binary | std::ios::ate};
        if (!in) { send_resp(404, "Not Found", "text/plain", "Not Found"); return; }
        auto sz = in.tellg();
        in.seekg(0);
        std::string data((size_t)sz, '\0');
        if (sz > 0) in.read(data.data(), sz);
        send_resp(200, "OK", "application/octet-stream", data);
        return;
    }

    // 4. Clean HTML directory listing at /
    std::ostringstream html;
    html << "<!doctype html><html><head><meta charset='utf-8'><title>NoWare Shared Files</title>"
         << "<style>body{font-family:Segoe UI,sans-serif;background:#0e131b;color:#e6edf3;padding:24px}"
         << "a{color:#58a6ff;text-decoration:none}li{margin:6px 0}</style></head><body>"
         << "<h2>NoWare Workstation — Live Shared Folders & Files</h2>"
         << "<p>WebDAV Mount (Windows): <code>net use Z: http://10.0.2.2:" << port_ << "</code></p><ul>";
    std::wstring sdir;
    std::vector<LinkedFolder> lfs;
    { std::lock_guard<std::mutex> lk(mtx_); sdir = share_dir_; lfs = linked_; }
    for (const auto& lf : lfs) {
        html << "<li>[Linked Folder" << (lf.read_only ? " RO" : " R/W") << "] <b>" << XmlEscape(lf.name) << "</b></li>";
    }
    if (!sdir.empty()) {
        WIN32_FIND_DATAW fd{};
        HANDLE hf = FindFirstFileW((sdir + L"\\*").c_str(), &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                std::wstring wn = fd.cFileName;
                if (wn == L"." || wn == L"..") continue;
                std::string n8 = WideToUtf8(wn);
                html << "<li><a href='/files/" << XmlEscape(n8) << "'>" << XmlEscape(n8) << "</a></li>";
            } while (FindNextFileW(hf, &fd));
            FindClose(hf);
        }
    }
    html << "</ul></body></html>";
    send_resp(200, "OK", "text/html; charset=utf-8", html.str());
}

} // namespace noware::share
