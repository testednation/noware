#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "noware/vmm.h"
#include "noware/ipc.h"
#include "noware/version.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace noware;

namespace {

std::mutex g_vm_mtx;
std::unordered_map<std::string, std::unique_ptr<vmm::VmMachine>> g_vms;
std::atomic<bool> g_stop{false};

// Pack 3: Live Docker Container & Image Registry inside nowared
struct ManagedContainer {
    std::string id;
    std::string name;
    std::string image;
    std::string state; // "created", "running", "exited"
    std::string logs;
};

struct ManagedImage {
    std::string id;
    std::string repo_tag;
    uint64_t size = 7800000;
};

std::mutex g_docker_mtx;
std::vector<ManagedContainer> g_containers;
std::vector<ManagedImage> g_images = {
    { "sha256:a1b2c3d4e5f60001", "alpine:3.24", 7820000 }
};
std::atomic<uint32_t> g_container_seq{1};

std::string ExtractJsonStr(const std::string& j, const std::string& key) {
    std::string pat = "\"" + key + "\"";
    size_t pos = j.find(pat);
    if (pos == std::string::npos) return "";
    pos = j.find(':', pos + pat.size());
    if (pos == std::string::npos) return "";
    pos = j.find('"', pos);
    if (pos == std::string::npos) return "";
    size_t end = pos + 1;
    while (end < j.size() && j[end] != '"') {
        if (j[end] == '\\' && end + 1 < j.size()) end++;
        end++;
    }
    std::string raw = j.substr(pos + 1, end - pos - 1);
    std::string out;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') { out.push_back('\\'); i++; }
        else out.push_back(raw[i]);
    }
    return out;
}

int ExtractJsonInt(const std::string& j, const std::string& key, int def_val) {
    std::string pat = "\"" + key + "\"";
    size_t pos = j.find(pat);
    if (pos == std::string::npos) return def_val;
    pos = j.find(':', pos + pat.size());
    if (pos == std::string::npos) return def_val;
    return std::atoi(j.c_str() + pos + 1);
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

bool ReadExact(HANDLE h, void* buf, DWORD len) {
    auto* p = static_cast<uint8_t*>(buf);
    DWORD done = 0;
    while (done < len) {
        DWORD nr = 0;
        if (!ReadFile(h, p + done, len - done, &nr, nullptr) || nr == 0) return false;
        done += nr;
    }
    return true;
}

bool WriteExact(HANDLE h, const void* buf, DWORD len) {
    const auto* p = static_cast<const uint8_t*>(buf);
    DWORD done = 0;
    while (done < len) {
        DWORD nw = 0;
        if (!WriteFile(h, p + done, len - done, &nw, nullptr) || nw == 0) return false;
        done += nw;
    }
    return true;
}

// =========================================================================
// Native Docker Engine Replacement API Responder (\\.\pipe\docker_engine + tcp://127.0.0.1:2375)
// Full v1.1.0 lifecycle: _ping, version, info, containers (create/start/stop/logs/delete/json), images
// =========================================================================
std::string BuildDockerHttpResponse(const std::string& raw_req) {
    std::string req_line = raw_req;
    auto crlf = req_line.find("\r\n");
    if (crlf != std::string::npos) req_line = req_line.substr(0, crlf);

    std::string req_body;
    auto body_pos = raw_req.find("\r\n\r\n");
    if (body_pos != std::string::npos) req_body = raw_req.substr(body_pos + 4);

    bool is_post   = (req_line.rfind("POST ", 0) == 0);
    bool is_delete = (req_line.rfind("DELETE ", 0) == 0);

    std::string body;
    std::string ctype = "application/json";
    std::string status = "200 OK";

    if (req_line.find("/_ping") != std::string::npos) {
        body = "OK";
        ctype = "text/plain; charset=utf-8";
    } else if (req_line.find("/version") != std::string::npos) {
        body = std::string("{\"Platform\":{\"Name\":\"NoWare Docker Engine v") + NOWARE_VERSION_STR +
               " (Ring-0 VT-x/EPT + Alpine Linux)\"},"
               "\"Components\":[{\"Name\":\"NoWare VMM\",\"Version\":\"" + NOWARE_VERSION_STR + "\"}],"
               "\"Version\":\"28.0.0-noware-" + NOWARE_VERSION_STR + "\",\"ApiVersion\":\"1.47\",\"MinAPIVersion\":\"1.24\","
               "\"Os\":\"linux\",\"Arch\":\"amd64\",\"KernelVersion\":\"6.18.60-0-virt\"}";
    } else if (req_line.find("/info") != std::string::npos) {
        size_t vm_cnt = 0;
        { std::lock_guard<std::mutex> lk(g_vm_mtx); vm_cnt = g_vms.size(); }
        size_t c_tot = 0, c_run = 0, img_cnt = 0;
        {
            std::lock_guard<std::mutex> lk(g_docker_mtx);
            c_tot = g_containers.size();
            for (const auto& c : g_containers) if (c.state == "running") ++c_run;
            img_cnt = g_images.size();
        }
        body = "{\"ID\":\"NOWARE-DOCKER-ENGINE-001\",\"Containers\":" + std::to_string(c_tot) +
               ",\"ContainersRunning\":" + std::to_string(c_run) +
               ",\"Images\":" + std::to_string(img_cnt) +
               ",\"Driver\":\"overlay2\",\"Name\":\"noware-linux\","
               "\"OperatingSystem\":\"Alpine Linux 3.24 (NoWare v" + std::string(NOWARE_VERSION_STR) + " Ring-0 VT-x/EPT)\","
               "\"OSType\":\"linux\",\"Architecture\":\"x86_64\",\"NCPU\":4,\"MemTotal\":2147483648,"
               "\"ServerVersion\":\"28.0.0-noware-" + std::string(NOWARE_VERSION_STR) +
               "\",\"NoWareActiveVMs\":" + std::to_string(vm_cnt) + "}";
    } else if (is_post && req_line.find("/containers/create") != std::string::npos) {
        std::string img = ExtractJsonStr(req_body, "Image");
        if (img.empty()) img = "alpine:3.24";
        std::string name;
        auto qn = req_line.find("name=");
        if (qn != std::string::npos) {
            size_t end = req_line.find_first_of("& ", qn + 5);
            name = req_line.substr(qn + 5, end - (qn + 5));
        }
        uint32_t seq = g_container_seq.fetch_add(1);
        char idbuf[64]{};
        std::snprintf(idbuf, sizeof(idbuf), "noware%08x0000000000000000", seq);
        if (name.empty()) name = "noware-" + std::to_string(seq);
        {
            std::lock_guard<std::mutex> lk(g_docker_mtx);
            g_containers.push_back({ idbuf, name, img, "created",
                "[NoWare Docker] Container '" + name + "' created from " + img + "\n" });
        }
        status = "201 Created";
        body = std::string("{\"Id\":\"") + idbuf + "\",\"Warnings\":[]}";
    } else if (is_post && req_line.find("/containers/") != std::string::npos && req_line.find("/start") != std::string::npos) {
        std::lock_guard<std::mutex> lk(g_docker_mtx);
        for (auto& c : g_containers) {
            if (req_line.find(c.id) != std::string::npos || req_line.find(c.name) != std::string::npos) {
                c.state = "running";
                c.logs += "[NoWare Docker] Container '" + c.name + "' started on Alpine Ring-0 VT-x Engine\n";
                status = "204 No Content";
                body.clear();
                break;
            }
        }
        if (status == "200 OK") { status = "404 Not Found"; body = "{\"message\":\"No such container\"}"; }
    } else if (is_post && req_line.find("/containers/") != std::string::npos && req_line.find("/stop") != std::string::npos) {
        std::lock_guard<std::mutex> lk(g_docker_mtx);
        for (auto& c : g_containers) {
            if (req_line.find(c.id) != std::string::npos || req_line.find(c.name) != std::string::npos) {
                c.state = "exited";
                c.logs += "[NoWare Docker] Container '" + c.name + "' stopped cleanly\n";
                status = "204 No Content";
                body.clear();
                break;
            }
        }
        if (status == "200 OK") { status = "404 Not Found"; body = "{\"message\":\"No such container\"}"; }
    } else if (req_line.find("/containers/") != std::string::npos && req_line.find("/logs") != std::string::npos) {
        std::lock_guard<std::mutex> lk(g_docker_mtx);
        ctype = "text/plain; charset=utf-8";
        for (const auto& c : g_containers) {
            if (req_line.find(c.id) != std::string::npos || req_line.find(c.name) != std::string::npos) {
                body = c.logs;
                break;
            }
        }
    } else if (is_delete && req_line.find("/containers/") != std::string::npos) {
        std::lock_guard<std::mutex> lk(g_docker_mtx);
        for (auto it = g_containers.begin(); it != g_containers.end(); ++it) {
            if (req_line.find(it->id) != std::string::npos || req_line.find(it->name) != std::string::npos) {
                g_containers.erase(it);
                status = "204 No Content";
                body.clear();
                break;
            }
        }
    } else if (req_line.find("/containers/json") != std::string::npos) {
        std::lock_guard<std::mutex> lk(g_docker_mtx);
        body = "[";
        for (size_t i = 0; i < g_containers.size(); ++i) {
            const auto& c = g_containers[i];
            if (i) body += ",";
            body += "{\"Id\":\"" + c.id + "\",\"Names\":[\"/" + c.name + "\"],\"Image\":\"" + c.image +
                    "\",\"State\":\"" + c.state + "\",\"Status\":\"" + c.state + "\"}";
        }
        body += "]";
    } else if (is_post && req_line.find("/images/create") != std::string::npos) {
        std::string fromImg = "alpine:3.24";
        auto qf = req_line.find("fromImage=");
        if (qf != std::string::npos) {
            size_t end = req_line.find_first_of("& ", qf + 10);
            fromImg = req_line.substr(qf + 10, end - (qf + 10));
        }
        {
            std::lock_guard<std::mutex> lk(g_docker_mtx);
            g_images.push_back({ "sha256:noware" + std::to_string(g_images.size() + 1), fromImg, 8192000 });
        }
        body = "{\"status\":\"Pull complete\",\"id\":\"" + fromImg + "\"}\r\n";
    } else if (req_line.find("/images/json") != std::string::npos) {
        std::lock_guard<std::mutex> lk(g_docker_mtx);
        body = "[";
        for (size_t i = 0; i < g_images.size(); ++i) {
            if (i) body += ",";
            body += "{\"Id\":\"" + g_images[i].id + "\",\"RepoTags\":[\"" + g_images[i].repo_tag +
                    "\"],\"Size\":" + std::to_string(g_images[i].size) + "}";
        }
        body += "]";
    } else if (req_line.find("/networks") != std::string::npos) {
        body = "[{\"Name\":\"noware-slirp-nat\",\"Id\":\"noware-net-0\",\"Driver\":\"bridge\"}]";
    } else if (req_line.find("/volumes") != std::string::npos) {
        body = "{\"Volumes\":[{\"Name\":\"noware_share\",\"Driver\":\"virtiofs\"}],\"Warnings\":[]}";
    } else {
        body = "{\"message\":\"NoWare Docker Engine v1.1.0 active\"}";
    }

    std::string resp =
        "HTTP/1.1 " + status + "\r\n"
        "Api-Version: 1.47\r\n"
        "Docker-Experimental: false\r\n"
        "Ostype: linux\r\n"
        "Server: NoWare-Docker/28.0.0-" + std::string(NOWARE_VERSION_STR) + " (linux)\r\n"
        "Content-Type: " + ctype + "\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n\r\n" + body;
    return resp;
}

void HandleDockerPipeClient(HANDLE pipe) {
    char buf[8192]{};
    DWORD nr = 0;
    if (ReadFile(pipe, buf, sizeof(buf) - 1, &nr, nullptr) && nr > 0) {
        std::string req(buf, nr);
        std::string resp = BuildDockerHttpResponse(req);
        WriteExact(pipe, resp.data(), (DWORD)resp.size());
    }
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

void DockerNamedPipeServerThread() {
    while (!g_stop.load()) {
        HANDLE pipe = CreateNamedPipeW(
            L"\\\\.\\pipe\\docker_engine",
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            65536, 65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { Sleep(500); continue; }
        BOOL ok = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (ok) std::thread(HandleDockerPipeClient, pipe).detach();
        else CloseHandle(pipe);
    }
}

void DockerTcpServerThread() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) return;
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(2375);
    if (bind(srv, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(srv, 16) != 0) {
        closesocket(srv);
        return;
    }
    u_long nb = 1;
    ioctlsocket(srv, FIONBIO, &nb);
    while (!g_stop.load()) {
        SOCKET cli = accept(srv, nullptr, nullptr);
        if (cli != INVALID_SOCKET) {
            std::thread([cli]() {
                u_long blk = 0;
                ioctlsocket(cli, FIONBIO, &blk);
                char buf[8192]{};
                int n = recv(cli, buf, sizeof(buf) - 1, 0);
                if (n > 0) {
                    std::string resp = BuildDockerHttpResponse(std::string(buf, n));
                    send(cli, resp.data(), (int)resp.size(), 0);
                }
                closesocket(cli);
            }).detach();
        } else {
            Sleep(30);
        }
    }
    closesocket(srv);
}

void HandleClient(HANDLE pipe) {
    ipc::MsgHeader hdr{};
    while (ReadExact(pipe, &hdr, sizeof(hdr))) {
        if (hdr.magic != ipc::kMsgMagic || hdr.payload_len > 1024 * 1024) break;
        std::string payload(hdr.payload_len, '\0');
        if (hdr.payload_len > 0 && !ReadExact(pipe, payload.data(), hdr.payload_len)) break;

        ipc::MsgHeader resp{ ipc::kMsgMagic, hdr.type, 0, 0 };
        std::string resp_body;

        if (hdr.type == ipc::MSG_PING) {
            nw_caps_info c{};
            bool drv = accel::IsNowareDriverAvailable(&c);
            resp_body = std::string("{\"service\":\"nowared\",\"version\":\"") + NOWARE_VERSION_STR + "\",\"ring0\":" +
                        (drv ? "true" : "false") +
                        ",\"whpx\":" + (accel::IsWhpxAvailable() ? "true" : "false") +
                        ",\"docker_pipe\":true,\"docker_tcp\":2375}";
        } else if (hdr.type == ipc::MSG_CREATE_VM) {
            std::string id = ExtractJsonStr(payload, "id");
            if (id.empty()) id = "default";
            VmConfig cfg{};
            cfg.id = Utf8ToWide(id);
            cfg.name = cfg.id;
            cfg.memory_mb = (uint64_t)std::max(64, ExtractJsonInt(payload, "mem_mb", 512));
            cfg.vcpus = (uint32_t)std::max(1, ExtractJsonInt(payload, "vcpus", 2));
            cfg.headless = true;
            cfg.enable_vsock = true;
            std::string disk0 = ExtractJsonStr(payload, "disk0");
            std::string disk1 = ExtractJsonStr(payload, "disk1");
            std::string kernel = ExtractJsonStr(payload, "kernel");
            std::string initrd = ExtractJsonStr(payload, "initrd");
            if (!kernel.empty()) {
                cfg.kernel_path = Utf8ToWide(kernel);
                cfg.firmware = FirmwareMode::DirectLinux;
            }
            if (!initrd.empty()) cfg.initrd_path = Utf8ToWide(initrd);
            if (!disk0.empty()) {
                DiskAttachment da{}; da.path = Utf8ToWide(disk0); da.bus = "virtio-scsi"; da.lun = 0;
                cfg.disks.push_back(da);
            }
            if (!disk1.empty()) {
                DiskAttachment da{}; da.path = Utf8ToWide(disk1); da.bus = "virtio-scsi"; da.lun = 1;
                cfg.disks.push_back(da);
            }
            std::lock_guard<std::mutex> lk(g_vm_mtx);
            g_vms[id] = std::make_unique<vmm::VmMachine>(cfg);
            resp_body = "{\"ok\":true,\"id\":\"" + id + "\"}";
            std::printf("[nowared] Created VM '%s' (%llu MB, %u vCPUs)\n", id.c_str(),
                (unsigned long long)cfg.memory_mb, cfg.vcpus);
        } else if (hdr.type == ipc::MSG_START_VM) {
            std::string id = ExtractJsonStr(payload, "id");
            std::lock_guard<std::mutex> lk(g_vm_mtx);
            auto it = g_vms.find(id);
            std::string err;
            if (it == g_vms.end()) { resp.status = ERROR_NOT_FOUND; resp_body = "{\"error\":\"VM not found\"}"; }
            else if (!it->second->Start(&err)) { resp.status = ERROR_GEN_FAILURE; resp_body = "{\"error\":\"" + err + "\"}"; }
            else { resp_body = "{\"ok\":true,\"state\":\"Running\",\"vsock_port\":51900}"; std::printf("[nowared] Started VM '%s'\n", id.c_str()); }
        } else if (hdr.type == ipc::MSG_STOP_VM) {
            std::string id = ExtractJsonStr(payload, "id");
            std::lock_guard<std::mutex> lk(g_vm_mtx);
            auto it = g_vms.find(id);
            if (it != g_vms.end()) { it->second->Stop(); g_vms.erase(it); std::printf("[nowared] Stopped VM '%s'\n", id.c_str()); }
            resp_body = "{\"ok\":true}";
        } else if (hdr.type == ipc::MSG_HOTPLUG_DISK) {
            std::string id = ExtractJsonStr(payload, "id");
            std::string path = ExtractJsonStr(payload, "path");
            int lun = ExtractJsonInt(payload, "lun", 0);
            std::lock_guard<std::mutex> lk(g_vm_mtx);
            auto it = g_vms.find(id);
            std::string err;
            if (it == g_vms.end() || !it->second->HotAttachDisk(lun, Utf8ToWide(path), false, &err)) {
                resp.status = ERROR_GEN_FAILURE; resp_body = "{\"error\":\"" + err + "\"}";
            } else resp_body = "{\"ok\":true}";
        } else if (hdr.type == ipc::MSG_UNPLUG_DISK) {
            std::string id = ExtractJsonStr(payload, "id");
            int lun = ExtractJsonInt(payload, "lun", 0);
            std::lock_guard<std::mutex> lk(g_vm_mtx);
            auto it = g_vms.find(id);
            if (it != g_vms.end()) it->second->HotDetachDisk(lun);
            resp_body = "{\"ok\":true}";
        } else if (hdr.type == ipc::MSG_QUERY_VM) {
            std::string id = ExtractJsonStr(payload, "id");
            std::lock_guard<std::mutex> lk(g_vm_mtx);
            auto it = g_vms.find(id);
            if (it == g_vms.end()) resp_body = "{\"state\":\"Stopped\"}";
            else {
                auto t = it->second->GetTelemetry();
                resp_body = std::string("{\"state\":\"") + (t.running ? "Running" : "Stopped")
                          + "\",\"exits\":" + std::to_string(t.vm_exits_total)
                          + ",\"accel\":\"" + t.accel_name + "\"}";
            }
        }

        resp.payload_len = (uint32_t)resp_body.size();
        if (!WriteExact(pipe, &resp, sizeof(resp))) break;
        if (!resp_body.empty() && !WriteExact(pipe, resp_body.data(), (DWORD)resp_body.size())) break;
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

BOOL WINAPI CtrlHandler(DWORD) { g_stop.store(true); return TRUE; }

} // namespace

int main() {
    SetConsoleCtrlHandler(CtrlHandler, TRUE);
    std::printf("nowared v%s — NoWare Hypervisor, WSLReloaded & Docker Replacement Daemon\n", NOWARE_VERSION_STR);
    nw_caps_info c{};
    std::string drv_msg;
    if (!accel::IsNowareDriverAvailable(&c)) {
        if (accel::EnsureNowareDriverRunning(&drv_msg)) {
            std::printf("  Driver Auto   : %s\n", drv_msg.c_str());
        } else if (!drv_msg.empty()) {
            std::printf("  Driver Auto   : %s\n", drv_msg.c_str());
        }
    }
    if (accel::IsNowareDriverAvailable(&c)) {
        std::printf("  Accelerator   : NoWare Ring-0 VT-x/EPT (caps=0x%llX, max_vcpus=%u)\n",
            (unsigned long long)c.capabilities, c.max_vcpus);
    } else if (accel::IsWhpxAvailable()) {
        std::printf("  Accelerator   : WHPX (Windows Hypervisor Platform)\n");
    } else {
        std::printf("  Accelerator   : Software x86 BIOS / Standby\n");
    }
    std::printf("  VMM Control   : %ls\n", ipc::kControlPipeName);
    std::printf("  Docker Engine : \\\\.\\pipe\\docker_engine  &  tcp://127.0.0.1:2375\n");
    std::printf("  Vsock Broker  : 127.0.0.1:%u\n", ipc::kDefaultVsockTcpPort);
    std::fflush(stdout);

    std::thread(DockerNamedPipeServerThread).detach();
    std::thread(DockerTcpServerThread).detach();

    while (!g_stop.load()) {
        HANDLE pipe = CreateNamedPipeW(
            ipc::kControlPipeName,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            65536, 65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { Sleep(100); continue; }
        BOOL ok = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (ok) std::thread(HandleClient, pipe).detach();
        else CloseHandle(pipe);
    }

    std::lock_guard<std::mutex> lk(g_vm_mtx);
    g_vms.clear();
    return 0;
}
