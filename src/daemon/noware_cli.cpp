#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/vmm.h"
#include "noware/ipc.h"
#include <cstdio>
#include <string>

static void PrintUsage() {
    std::printf(
        "noware-cli — NoWare KVM-Class Hypervisor CLI\n"
        "Usage:\n"
        "  noware-cli status                   Show Ring-0 VT-x/EPT & WHPX status\n"
        "  noware-cli run [--mem MB] [--vcpus N] [--disk PATH] [--kernel BZIMAGE] [--initrd PATH] [--seconds N]\n"
        "  noware-cli ping                     Ping running nowared daemon\n");
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { PrintUsage(); return 1; }
    std::wstring cmd = argv[1];

    if (cmd == L"status") {
        nw_caps_info c{};
        bool r0 = noware::accel::IsNowareDriverAvailable(&c);
        bool wh = noware::accel::IsWhpxAvailable();
        std::printf("NoWare Ring-0 Driver (\\\\.\\NoWareHV) : %s", r0 ? "ACTIVE" : "Not loaded");
        if (r0) {
            std::printf(" (API v%u, caps=0x%llX: %s%s%s%s, max_vcpus=%u)",
                c.api_version, (unsigned long long)c.capabilities,
                (c.capabilities & NW_CAP_VTX) ? "VT-x " : "",
                (c.capabilities & NW_CAP_EPT) ? "EPT " : "",
                (c.capabilities & NW_CAP_UNRESTRICTED_GUEST) ? "UG " : "",
                (c.capabilities & NW_CAP_VPID) ? "VPID" : "",
                c.max_vcpus);
        }
        std::printf("\nWindows Hypervisor Platform (WHPX)  : %s\n", wh ? "AVAILABLE" : "Unavailable (Hyper-V Off)");
        return 0;
    }

    if (cmd == L"ping") {
        HANDLE h = CreateFileW(noware::ipc::kControlPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            std::fprintf(stderr, "nowared daemon not running (err %lu)\n", GetLastError());
            return 1;
        }
        noware::ipc::MsgHeader req{ noware::ipc::kMsgMagic, noware::ipc::MSG_PING, 0, 0 };
        DWORD nw = 0, nr = 0;
        WriteFile(h, &req, sizeof(req), &nw, nullptr);
        noware::ipc::MsgHeader resp{};
        if (ReadFile(h, &resp, sizeof(resp), &nr, nullptr) && nr == sizeof(resp)) {
            std::string body(resp.payload_len, '\0');
            if (resp.payload_len > 0) ReadFile(h, body.data(), resp.payload_len, &nr, nullptr);
            std::printf("nowared response: %s\n", body.c_str());
        }
        CloseHandle(h);
        return 0;
    }

    if (cmd == L"run") {
        noware::VmConfig cfg{};
        cfg.memory_mb = 256;
        cfg.vcpus = 1;
        cfg.firmware = noware::FirmwareMode::Uefi;
        int run_sec = 3;
        for (int i = 2; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--mem" && i + 1 < argc) cfg.memory_mb = _wtoi(argv[++i]);
            else if (a == L"--vcpus" && i + 1 < argc) cfg.vcpus = _wtoi(argv[++i]);
            else if (a == L"--uefi") cfg.firmware = noware::FirmwareMode::Uefi;
            else if (a == L"--monitor") cfg.firmware = noware::FirmwareMode::BuiltInMonitor;
            else if (a == L"--iso" && i + 1 < argc) cfg.iso_path = argv[++i];
            else if (a == L"--disk" && i + 1 < argc) {
                noware::DiskAttachment da{};
                da.path = argv[++i];
                da.use_cow_overlay = true;
                cfg.disks.push_back(da);
            } else if (a == L"--kernel" && i + 1 < argc) {
                cfg.kernel_path = argv[++i];
                cfg.firmware = noware::FirmwareMode::DirectLinux;
            } else if (a == L"--initrd" && i + 1 < argc) cfg.initrd_path = argv[++i];
            else if (a == L"--seconds" && i + 1 < argc) run_sec = _wtoi(argv[++i]);
        }

        noware::vmm::VmMachine vm(cfg);
        vm.SetSerialOutputCallback([](char ch) { std::putchar(ch); std::fflush(stdout); });
        std::string err;
        if (!vm.Start(&err)) {
            std::fprintf(stderr, "VM Start failed: %s\n", err.c_str());
            return 1;
        }
        Sleep((DWORD)run_sec * 1000);
        auto t = vm.GetTelemetry();
        std::printf("\n[Telemetry] Accel=%s | GPU=%s | Exits=%llu (IO=%llu, MMIO=%llu)\n",
            t.accel_name.c_str(), t.gpu_name.c_str(),
            (unsigned long long)t.vm_exits_total,
            (unsigned long long)t.io_exits,
            (unsigned long long)t.mmio_exits);
        vm.Stop();
        return 0;
    }

    PrintUsage();
    return 1;
}
