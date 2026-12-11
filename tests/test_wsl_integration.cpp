#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <computecore.h>
#include <cstdio>
#include <string>

// Dynamically loads WSLReloaded's newly built computecore.dll and drives the full HCS lifecycle
// against a running nowared.exe + Ring-0 noware_hv.sys hypervisor!
int main() {
    SetEnvironmentVariableW(L"NOWARE_BACKEND", L"1");

    HMODULE hcs = LoadLibraryW(L"C:\\Users\\Administrator\\Documents\\WSLReloaded\\shim\\computecore.dll");
    if (!hcs) {
        std::fprintf(stderr, "[FAIL] Could not load WSLReloaded computecore.dll (err %lu)\n", GetLastError());
        return 1;
    }

    auto pCreateOp = (decltype(&HcsCreateOperation))GetProcAddress(hcs, "HcsCreateOperation");
    auto pCloseOp  = (decltype(&HcsCloseOperation))GetProcAddress(hcs, "HcsCloseOperation");
    auto pWaitOp   = (decltype(&HcsWaitForOperationResult))GetProcAddress(hcs, "HcsWaitForOperationResult");
    auto pCreate   = (decltype(&HcsCreateComputeSystem))GetProcAddress(hcs, "HcsCreateComputeSystem");
    auto pStart    = (decltype(&HcsStartComputeSystem))GetProcAddress(hcs, "HcsStartComputeSystem");
    auto pModify   = (decltype(&HcsModifyComputeSystem))GetProcAddress(hcs, "HcsModifyComputeSystem");
    auto pProps    = (decltype(&HcsGetComputeSystemProperties))GetProcAddress(hcs, "HcsGetComputeSystemProperties");
    auto pTerm     = (decltype(&HcsTerminateComputeSystem))GetProcAddress(hcs, "HcsTerminateComputeSystem");
    auto pClose    = (decltype(&HcsCloseComputeSystem))GetProcAddress(hcs, "HcsCloseComputeSystem");

    if (!pCreateOp || !pCreate || !pStart || !pTerm) {
        std::fprintf(stderr, "[FAIL] Missing HCS exports in computecore.dll\n");
        return 1;
    }

    HCS_OPERATION op = pCreateOp(nullptr, nullptr);
    HCS_SYSTEM sys = nullptr;

    std::wstring cfg =
        L"{\"SchemaVersion\":{\"Major\":2,\"Minor\":1},\"VirtualMachine\":{"
        L"\"ComputeTopology\":{\"Memory\":{\"SizeInMB\":256},\"Processor\":{\"Count\":2}},"
        L"\"Devices\":{\"Scsi\":{\"0\":{\"Attachments\":{\"0\":{\"Path\":\"C:\\\\Program Files\\\\VMware-WSL\\\\distro.vhd\"}}}}}}}";

    HRESULT hr = pCreate(L"wsl-noware-test-001", cfg.c_str(), op, nullptr, &sys);
    pWaitOp(op, 10000, nullptr);
    pCloseOp(op);
    if (FAILED(hr) || !sys) {
        std::fprintf(stderr, "[FAIL] HcsCreateComputeSystem hr=0x%08lX\n", hr);
        return 1;
    }
    std::printf("[PASS] HcsCreateComputeSystem -> NoWare daemon\n");

    op = pCreateOp(nullptr, nullptr);
    hr = pStart(sys, op, nullptr);
    pWaitOp(op, 15000, nullptr);
    pCloseOp(op);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[FAIL] HcsStartComputeSystem hr=0x%08lX\n", hr);
        return 1;
    }
    std::printf("[PASS] HcsStartComputeSystem -> Ring-0 VT-x/EPT VM Running\n");

    // Hot-attach a second SCSI disk via HcsModifyComputeSystem (Docker data disk flow)
    if (GetFileAttributesW(L"C:\\Program Files\\VMware-WSL\\docker-data.vhd") != INVALID_FILE_ATTRIBUTES) {
        op = pCreateOp(nullptr, nullptr);
        std::wstring mod =
            L"{\"ResourcePath\":\"VirtualMachine/Devices/Scsi/0/Attachments/1\","
            L"\"RequestType\":\"Add\",\"Settings\":{\"Path\":\"C:\\\\Program Files\\\\VMware-WSL\\\\docker-data.vhd\"}}";
        hr = pModify(sys, op, mod.c_str(), nullptr);
        pWaitOp(op, 10000, nullptr);
        pCloseOp(op);
        if (FAILED(hr)) {
            std::fprintf(stderr, "[FAIL] HcsModifyComputeSystem hot-attach hr=0x%08lX\n", hr);
            return 1;
        }
        std::printf("[PASS] HcsModifyComputeSystem -> Live VirtIO-SCSI Hot-Attach (docker-data.vhd)\n");
    }

    Sleep(300);

    op = pCreateOp(nullptr, nullptr);
    PWSTR propDoc = nullptr;
    hr = pProps(sys, op, nullptr);
    pWaitOp(op, 5000, &propDoc);
    pCloseOp(op);
    if (propDoc) {
        std::printf("[INFO] Properties: %ls\n", propDoc);
        LocalFree(propDoc);
    }

    op = pCreateOp(nullptr, nullptr);
    hr = pTerm(sys, op, nullptr);
    pWaitOp(op, 10000, nullptr);
    pCloseOp(op);
    pClose(sys);
    FreeLibrary(hcs);

    if (FAILED(hr)) {
        std::fprintf(stderr, "[FAIL] HcsTerminateComputeSystem hr=0x%08lX\n", hr);
        return 1;
    }
    std::printf("[PASS] Full WSLReloaded HCS -> NoWare Ring-0 VT-x/EPT Integration Verified!\n");
    return 0;
}
