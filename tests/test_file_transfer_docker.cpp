#include "noware/features.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

int main() {
    std::cout << "=== NoWare File/Folder Transfer & Alpine ISO Test ===\n";

    fs::path tmpRoot = fs::temp_directory_path() / "noware_transfer_test_src";
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    fs::create_directories(tmpRoot / "my_docker_project" / "app" / "sub", ec);

    {
        std::ofstream f(tmpRoot / "hello.txt");
        f << "Hello from NoWare Drag-and-Drop!\n";
    }
    {
        std::ofstream f(tmpRoot / "my_docker_project" / "docker-compose.yml");
        f << "services:\n  web:\n    image: alpine:3.24\n";
    }
    {
        std::ofstream f(tmpRoot / "my_docker_project" / "app" / "sub" / "index.html");
        f << "<h1>NoWare Shared Folder Works!</h1>\n";
    }

    const std::wstring vmId = L"test-transfer-vm";
    fs::path shareDir(noware::features::GetVmShareDir(vmId));
    fs::remove_all(shareDir, ec);

    // 1. Single file transfer
    std::string err;
    uint64_t files = 0, bytes = 0;
    assert(noware::features::TransferToVmShare(vmId, (tmpRoot / "hello.txt").wstring(), &files, &bytes, &err));
    assert(files == 1 && bytes > 10);
    assert(fs::exists(shareDir / "hello.txt"));
    std::cout << "[PASS] Single-file transfer (" << files << " file, " << bytes << " bytes)\n";

    // 2. Recursive folder transfer
    files = 0;
    bytes = 0;
    assert(noware::features::TransferToVmShare(vmId, (tmpRoot / "my_docker_project").wstring(), &files, &bytes, &err));
    assert(files == 2 && bytes > 30);
    assert(fs::exists(shareDir / "my_docker_project" / "docker-compose.yml"));
    assert(fs::exists(shareDir / "my_docker_project" / "app" / "sub" / "index.html"));
    std::cout << "[PASS] Recursive folder transfer (" << files << " files, " << bytes << " bytes)\n";

    // 3. List shared items
    auto items = noware::features::ListVmShareItems(vmId);
    assert(items.size() >= 2);
    std::cout << "[PASS] ListVmShareItems returned " << items.size() << " top-level items\n";

    // 4. Alpine ISO smart detection
    const std::wstring alpineIso = L"C:\\Program Files\\VMware-WSL\\alpine.iso";
    if (fs::exists(alpineIso)) {
        noware::VmConfig rec;
        std::string os = noware::features::DetectOsFromIso(alpineIso, rec);
        std::cout << "[PASS] DetectOsFromIso(alpine.iso) -> " << os
                  << " (vCPUs=" << rec.vcpus << ", RAM=" << rec.memory_mb << " MB)\n";
        assert(!os.empty());
    }

    fs::remove_all(tmpRoot, ec);
    fs::remove_all(shareDir, ec);
    std::cout << "=== ALL FILE TRANSFER & ALPINE TESTS PASSED ===\n";
    return 0;
}
