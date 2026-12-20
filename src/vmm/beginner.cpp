// NoWare beginner polish (v2.7.0) — see beginner.h.
#include "noware/beginner.h"
#include "noware/version.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wininet.h>
#endif

namespace noware::beginner {

const char* kReleasesUrl = "https://gitlab.com/ibay770/noware/-/releases";
const char* kGitLabLatestApiUrl =
    "https://gitlab.com/api/v4/projects/ibay770%2Fnoware/releases/permalink/latest";
const char* kLatestTxtUrl =
    "https://gitlab.com/ibay770/noware/-/raw/main/latest.txt";

namespace {
std::string Trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}
bool Truthy(const std::string& s) {
    std::string t = Trim(s);
    return t == "1" || t == "true" || t == "yes" || t == "on";
}
} // namespace

std::string DefaultWizardStatePath() {
    if (const char* env = std::getenv("NOWARE_WIZARD_STATE"); env && *env)
        return env;
#ifdef _WIN32
    char appdata[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableA("APPDATA", appdata, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
        return std::string(appdata) + "\\NoWare\\wizard.ini";
    return "wizard.ini";
#else
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::string(home) + "/.config/noware/wizard.ini";
    return "wizard.ini";
#endif
}

bool LoadWizardState(const std::string& path, WizardState* out) {
    *out = WizardState{};
    std::ifstream f(std::filesystem::u8path(path));
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Trim(line.substr(0, eq));
        std::string v = Trim(line.substr(eq + 1));
        if (k == "completed") out->completed = Truthy(v);
        else if (k == "skipped") out->skipped = Truthy(v);
        else if (k == "update_opt_in") out->update_opt_in = Truthy(v);
        else if (k == "context_menu") out->context_menu = Truthy(v);
        else if (k == "driver_offered") out->driver_offered = Truthy(v);
        else if (k == "completed_version") out->completed_version = v;
    }
    return true;
}

bool SaveWizardState(const std::string& path, const WizardState& st,
                     std::string* err) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::u8path(path);
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::trunc);
    if (!f) {
        if (err) *err = "cannot write wizard state to " + path;
        return false;
    }
    f << "# NoWare first-run wizard state (delete or `noware-cli wizard "
         "--reset` to see it again)\n";
    f << "completed=" << (st.completed ? 1 : 0) << "\n";
    f << "skipped=" << (st.skipped ? 1 : 0) << "\n";
    f << "update_opt_in=" << (st.update_opt_in ? 1 : 0) << "\n";
    f << "context_menu=" << (st.context_menu ? 1 : 0) << "\n";
    f << "driver_offered=" << (st.driver_offered ? 1 : 0) << "\n";
    f << "completed_version=" << st.completed_version << "\n";
    if (!f) {
        if (err) *err = "wizard state write failed: " + path;
        return false;
    }
    return true;
}

bool ResetWizardState(const std::string& path, std::string* err) {
    std::error_code ec;
    bool removed = std::filesystem::remove(std::filesystem::u8path(path), ec);
    if (ec && !removed) {
        if (err) *err = "cannot remove wizard state " + path + ": " + ec.message();
        return false;
    }
    return true; // already-absent counts as reset
}

bool WizardShouldRun(const std::string& path) {
    WizardState st;
    if (!LoadWizardState(path, &st)) return true;
    return !st.completed;
}

const std::vector<WizardStep>& WizardSteps() {
    static const std::vector<WizardStep> kSteps = {
        {"Welcome to NoWare",
         "NoWare runs virtual computers on this PC and can also test-boot "
         "a disk or ISO the way a real PC would, before you reboot into "
         "it. This short setup takes under a minute and only runs once. "
         "You can skip it; nothing here changes your system without "
         "asking first."},
        {"Bare Metal Boot",
         "Pick an ISO, disk image, USB stick or physical disk and NoWare "
         "boots it with standard PC hardware only (AHCI/NVMe storage, "
         "e1000 network, Secure Boot gate) - no virtual-machine "
         "shortcuts - then tells you in plain language whether it would "
         "boot on a real PC. The real disk is opened read-only and every "
         "write goes to a throwaway overlay, so testing can never "
         "damage it."},
        {"Ring-0 driver (optional)",
         "The bundled noware_hv.sys driver gives bare-metal VT-x/EPT "
         "speed. It is UNSIGNED and not load-tested: 64-bit Windows with "
         "Secure Boot/HVCI will refuse it unless you enable test-signing "
         "yourself. NoWare works without it (software CPU + device "
         "models), and the installer never changes signing settings. "
         "You can install it later from the driver folder."},
        {"Right-click menus (optional)",
         "Add 'Boot with NoWare' and 'Boot as Bare Metal with NoWare' to "
         "the Explorer right-click menu for ISO/VHD/VHDX/QCOW2 and 11 "
         "other formats. This is per-user (HKCU) and needs no admin."},
        {"Update checks (optional)",
         "NoWare can check GitLab for a newer release when it starts and "
         "tell you if one exists. It never downloads or installs "
         "anything by itself. You can also check any time with the "
         "'Check for updates' button or `noware-cli update-check`."},
    };
    return kSteps;
}

std::string DriverStatusText(bool driver_running) {
    if (driver_running)
        return "Ring-0 driver: RUNNING (noware_hv.sys loaded, VT-x/EPT "
               "available).";
    return "Ring-0 driver: not running. The bundled noware_hv.sys is "
           "unsigned and not load-tested - 64-bit Windows with Secure "
           "Boot/HVCI refuses unsigned drivers unless you enable "
           "test-signing yourself. NoWare still works without it.";
}

// ---------------------------------------------------------- update check
SemVer ParseSemVer(const std::string& s) {
    SemVer v;
    std::string t = Trim(s);
    if (!t.empty() && (t[0] == 'v' || t[0] == 'V')) t = t.substr(1);
    int parts[3] = {0, 0, 0};
    int idx = 0;
    size_t i = 0;
    if (t.empty() || !std::isdigit((unsigned char)t[0])) return v;
    while (i < t.size() && idx < 3) {
        if (!std::isdigit((unsigned char)t[i])) break;
        int n = 0;
        while (i < t.size() && std::isdigit((unsigned char)t[i]))
            n = n * 10 + (t[i++] - '0');
        parts[idx++] = n;
        if (i < t.size() && t[i] == '.') { ++i; continue; }
        break;
    }
    if (idx == 0) return v;
    v.major = parts[0]; v.minor = parts[1]; v.patch = parts[2];
    v.valid = true;
    return v;
}

int CompareSemVer(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}

std::string ParseGitLabReleaseTag(const std::string& json) {
    const std::string key = "\"tag_name\"";
    size_t p = json.find(key);
    if (p == std::string::npos) return "";
    p = json.find(':', p + key.size());
    if (p == std::string::npos) return "";
    p = json.find('"', p);
    if (p == std::string::npos) return "";
    size_t e = json.find('"', p + 1);
    if (e == std::string::npos) return "";
    std::string tag = json.substr(p + 1, e - p - 1);
    return ParseSemVer(tag).valid ? tag : "";
}

std::string ParseLatestTxt(const std::string& body) {
    std::istringstream in(body);
    std::string first;
    std::getline(in, first);
    first = Trim(first);
    return ParseSemVer(first).valid ? first : "";
}

UpdateInfo EvaluateUpdate(const std::string& current,
                          const std::string& latest_tag) {
    UpdateInfo u;
    SemVer cur = ParseSemVer(current);
    SemVer lat = ParseSemVer(latest_tag);
    u.current = current;
    if (!lat.valid) {
        u.detail = "could not understand the latest version '" + latest_tag +
                   "' from the release server";
        return u;
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "%d.%d.%d", lat.major, lat.minor, lat.patch);
    u.latest = buf;
    u.ok = true;
    u.download_url = std::string(kReleasesUrl) + "/v" + u.latest;
    if (cur.valid && CompareSemVer(lat, cur) > 0) {
        u.update_available = true;
        u.detail = "Update available: NoWare v" + u.latest +
                   " (you have v" + current + "). Download: " +
                   u.download_url +
                   " - nothing was downloaded automatically.";
    } else {
        u.detail = "You are up to date: NoWare v" + current +
                   " is the latest release (v" + u.latest + ").";
    }
    return u;
}

namespace {
#ifdef _WIN32
bool FetchUrl(const char* url, std::string* body, std::string* err) {
    HINTERNET net = InternetOpenA("NoWare/" NOWARE_VERSION_STR " update-check",
                                  INTERNET_OPEN_TYPE_PRECONFIG, nullptr,
                                  nullptr, 0);
    if (!net) {
        *err = "cannot open network session (WinINet error " +
               std::to_string(GetLastError()) + ")";
        return false;
    }
    DWORD timeout_ms = 8000;
    InternetSetOptionA(net, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout_ms,
                       sizeof timeout_ms);
    InternetSetOptionA(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout_ms,
                       sizeof timeout_ms);
    HINTERNET req = InternetOpenUrlA(
        net, url, nullptr, 0,
        INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE |
            INTERNET_FLAG_SECURE,
        0);
    if (!req) {
        *err = "offline or release server unreachable (WinINet error " +
               std::to_string(GetLastError()) + ")";
        InternetCloseHandle(net);
        return false;
    }
    char buf[8192];
    DWORD got = 0;
    bool ok = true;
    while (InternetReadFile(req, buf, sizeof buf, &got) && got > 0) {
        body->append(buf, got);
        if (body->size() > 1024 * 1024) break; // release JSON is small
    }
    if (body->empty()) {
        *err = "release server returned an empty response";
        ok = false;
    }
    InternetCloseHandle(req);
    InternetCloseHandle(net);
    return ok;
}
#endif
} // namespace

UpdateInfo CheckForUpdates(const std::string& current_version) {
    UpdateInfo u;
    u.current = current_version;
#ifndef _WIN32
    u.detail = "update check needs Windows networking (WinINet); check " +
               std::string(kReleasesUrl) + " manually";
    return u;
#else
    std::string body, err;
    if (FetchUrl(kGitLabLatestApiUrl, &body, &err)) {
        std::string tag = ParseGitLabReleaseTag(body);
        if (!tag.empty()) return EvaluateUpdate(current_version, tag);
        err = "GitLab release response had no usable tag_name";
    }
    std::string body2, err2;
    if (FetchUrl(kLatestTxtUrl, &body2, &err2)) {
        std::string tag = ParseLatestTxt(body2);
        if (!tag.empty()) return EvaluateUpdate(current_version, tag);
        err2 = "latest.txt had no usable version";
    }
    u.detail = "update check failed: " + err + "; fallback: " + err2 +
               ". You may be offline - nothing was changed.";
    return u;
#endif
}

} // namespace noware::beginner
