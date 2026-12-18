// Pack 6: COM1-over-TCP Bridge (:4444), Host USB Device Inventory (SetupAPI), & GitLab Update Checker (WinINet)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wininet.h>
#include <setupapi.h>
#include "noware/v13_features.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "wininet.lib")
#pragma comment(lib, "setupapi.lib")

namespace noware::v13 {

// =========================================================================
// COM1-over-TCP Bridge (e.g., connect PuTTY / telnet 127.0.0.1 4444!)
// =========================================================================
struct SerialTcpBridge::Impl {
    uint16_t port = 4444;
    RxCallback on_rx;
    std::atomic<bool> running{false};
    std::thread accept_thread;
    std::mutex cli_mtx;
    std::vector<SOCKET> clients;

    void AcceptLoop() {
        SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (srv == INVALID_SOCKET) return;
        int opt = 1; setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (bind(srv, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(srv, 4) != 0) {
            closesocket(srv);
            return;
        }
        u_long nb = 1; ioctlsocket(srv, FIONBIO, &nb);
        while (running.load()) {
            SOCKET cli = accept(srv, nullptr, nullptr);
            if (cli != INVALID_SOCKET) {
                u_long blk = 0; ioctlsocket(cli, FIONBIO, &blk);
                const char* banner = "\r\n[NoWare COM1-over-TCP Bridge Connected]\r\n";
                send(cli, banner, (int)std::strlen(banner), 0);
                { std::lock_guard<std::mutex> lk(cli_mtx); clients.push_back(cli); }
                std::thread([this, cli]() {
                    char buf[256];
                    while (running.load()) {
                        int n = recv(cli, buf, sizeof(buf), 0);
                        if (n <= 0) break;
                        if (on_rx) on_rx(std::string(buf, n));
                    }
                    {
                        std::lock_guard<std::mutex> lk(cli_mtx);
                        clients.erase(std::remove(clients.begin(), clients.end(), cli), clients.end());
                    }
                    closesocket(cli);
                }).detach();
            } else {
                Sleep(30);
            }
        }
        closesocket(srv);
        std::lock_guard<std::mutex> lk(cli_mtx);
        for (SOCKET s : clients) closesocket(s);
        clients.clear();
    }
};

SerialTcpBridge::SerialTcpBridge() : impl_(std::make_unique<Impl>()) {}
SerialTcpBridge::~SerialTcpBridge() { Stop(); }

bool SerialTcpBridge::Start(uint16_t port, RxCallback on_rx) {
    Stop();
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    impl_->port = port;
    impl_->on_rx = std::move(on_rx);
    impl_->running.store(true);
    impl_->accept_thread = std::thread(&Impl::AcceptLoop, impl_.get());
    return true;
}

void SerialTcpBridge::Stop() {
    if (!impl_->running.exchange(false)) return;
    if (impl_->accept_thread.joinable()) impl_->accept_thread.join();
}

void SerialTcpBridge::BroadcastTx(char ch) {
    if (!impl_->running.load()) return;
    std::lock_guard<std::mutex> lk(impl_->cli_mtx);
    for (SOCKET s : impl_->clients) {
        send(s, &ch, 1, 0);
    }
}

bool SerialTcpBridge::IsRunning() const { return impl_->running.load(); }
uint16_t SerialTcpBridge::Port() const { return impl_->port; }

// =========================================================================
// Host USB Device Inventory via Win32 SetupAPI (works on XP through Win11!)
// =========================================================================
std::vector<HostUsbDeviceInfo> EnumerateHostUsbDevices() {
    std::vector<HostUsbDeviceInfo> out;
    HDEVINFO hdi = SetupDiGetClassDevsA(nullptr, "USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (hdi == INVALID_HANDLE_VALUE) return out;

    SP_DEVINFO_DATA did{};
    did.cbSize = sizeof(did);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(hdi, i, &did) && out.size() < 24; ++i) {
        char desc[256]{}, hwid[256]{};
        if (!SetupDiGetDeviceRegistryPropertyA(hdi, &did, SPDRP_FRIENDLYNAME, nullptr, (PBYTE)desc, sizeof(desc) - 1, nullptr)) {
            SetupDiGetDeviceRegistryPropertyA(hdi, &did, SPDRP_DEVICEDESC, nullptr, (PBYTE)desc, sizeof(desc) - 1, nullptr);
        }
        SetupDiGetDeviceRegistryPropertyA(hdi, &did, SPDRP_HARDWAREID, nullptr, (PBYTE)hwid, sizeof(hwid) - 1, nullptr);
        if (desc[0]) {
            out.push_back({ desc, hwid });
        }
    }
    SetupDiDestroyDeviceInfoList(hdi);
    return out;
}

// =========================================================================
// Live GitLab Update Checker (reads latest.txt from gitlab.com/ibay770/noware)
// =========================================================================
UpdateCheckResult CheckGitLabLatestVersion(const std::string& current_ver) {
    UpdateCheckResult res{};
    res.current_version = current_ver;
    res.release_url = "https://gitlab.com/ibay770/noware/-/releases";

    HINTERNET hNet = InternetOpenA("NoWare-Updater/1.3.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hNet) { res.error = "WinINet init failed"; return res; }
    DWORD timeout = 4000;
    InternetSetOptionA(hNet, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
    InternetSetOptionA(hNet, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));

    HINTERNET hUrl = InternetOpenUrlA(
        hNet,
        "https://gitlab.com/ibay770/noware/-/raw/main/latest.txt",
        nullptr, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
    if (!hUrl) {
        InternetCloseHandle(hNet);
        res.error = "Unable to reach GitLab (offline?)";
        return res;
    }

    char buf[128]{};
    DWORD rd = 0;
    if (InternetReadFile(hUrl, buf, sizeof(buf) - 1, &rd) && rd > 0) {
        std::string v(buf, rd);
        while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ')) v.pop_back();
        if (!v.empty() && v[0] == 'v') v.erase(v.begin());
        res.checked = true;
        res.latest_version = v;
        res.update_available = (!v.empty() && v != current_ver);
        res.release_url = "https://gitlab.com/ibay770/noware/-/releases/v" + v;
    } else {
        res.error = "Empty response from GitLab";
    }
    InternetCloseHandle(hUrl);
    InternetCloseHandle(hNet);
    return res;
}

} // namespace noware::v13
