// Automated test for Apple macOS .dmg (UDIF koly + XML blkx/mish + Raw + Zlib UDZO + HFS+/APFS + Convert)
#include "noware/block.h"
#include "noware/features.h"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void WriteBE32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v & 0xFF);
}
void WriteBE64(uint8_t* p, uint64_t v) {
    WriteBE32(p, (uint32_t)(v >> 32));
    WriteBE32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

std::string Base64Encode(const uint8_t* data, size_t len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)data[i] << 16)
                   | ((i + 1 < len) ? ((uint32_t)data[i + 1] << 8) : 0)
                   | ((i + 2 < len) ? (uint32_t)data[i + 2] : 0);
        out.push_back(kTbl[(v >> 18) & 63]);
        out.push_back(kTbl[(v >> 12) & 63]);
        out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 63] : '=');
        out.push_back((i + 2 < len) ? kTbl[v & 63] : '=');
    }
    return out;
}

// Wrap raw payload in a valid RFC 1950 zlib stream using a stored DEFLATE block + Adler-32
std::vector<uint8_t> WrapZlibStored(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> z;
    z.push_back(0x78); // CMF: deflate, 32K window
    z.push_back(0x01); // FLG: (0x78*256 + 0x01) % 31 == 0
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t blk = (raw.size() - pos > 65535) ? 65535 : (raw.size() - pos);
        bool last = (pos + blk == raw.size());
        z.push_back(last ? 0x01 : 0x00); // BFINAL | BTYPE=00 (stored)
        uint16_t len = (uint16_t)blk;
        uint16_t nlen = (uint16_t)(~len);
        z.push_back((uint8_t)(len & 0xFF));  z.push_back((uint8_t)(len >> 8));
        z.push_back((uint8_t)(nlen & 0xFF)); z.push_back((uint8_t)(nlen >> 8));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + blk);
        pos += blk;
    }
    // Adler-32 trailer
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t b : raw) { s1 = (s1 + b) % 65521; s2 = (s2 + s1) % 65521; }
    uint32_t adler = (s2 << 16) | s1;
    uint8_t ab[4]; WriteBE32(ab, adler);
    z.insert(z.end(), ab, ab + 4);
    return z;
}

void BuildSyntheticUdifDmg(const fs::path& path, bool useZlib, const std::vector<uint8_t>& virtualDisk) {
    assert(virtualDisk.size() % 512 == 0);
    uint64_t totalSectors = virtualDisk.size() / 512;

    std::vector<uint8_t> dataFork = useZlib ? WrapZlibStored(virtualDisk) : virtualDisk;

    // Build mish table (204-byte header + 2 * 40-byte chunks: 1 data chunk + 1 terminator)
    std::vector<uint8_t> mish(204 + 80, 0);
    std::memcpy(mish.data(), "mish", 4);
    WriteBE32(mish.data() + 4, 1);
    WriteBE64(mish.data() + 8, 0);             // sectorNumber
    WriteBE64(mish.data() + 16, totalSectors); // sectorCount
    WriteBE64(mish.data() + 24, 0);            // dataOffset
    WriteBE32(mish.data() + 200, 2);           // numberOfBlockChunks

    // Chunk 0: Raw (0x00000001) or Zlib (0x80000005)
    WriteBE32(mish.data() + 204 + 0, useZlib ? 0x80000005u : 0x00000001u);
    WriteBE64(mish.data() + 204 + 8, 0);
    WriteBE64(mish.data() + 204 + 16, totalSectors);
    WriteBE64(mish.data() + 204 + 24, 0);
    WriteBE64(mish.data() + 204 + 32, dataFork.size());

    // Chunk 1: End terminator (0xFFFFFFFF)
    WriteBE32(mish.data() + 204 + 40, 0xFFFFFFFFu);

    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict><key>resource-fork</key><dict><key>blkx</key><array>"
        "<dict><key>Data</key><data>" + Base64Encode(mish.data(), mish.size()) + "</data></dict>"
        "</array></dict></dict></plist>\n";

    uint64_t xmlOff = dataFork.size();
    uint8_t koly[512]{};
    std::memcpy(koly, "koly", 4);
    WriteBE32(koly + 4, 4);
    WriteBE32(koly + 8, 512);
    WriteBE64(koly + 24, 0);
    WriteBE64(koly + 32, dataFork.size());
    WriteBE64(koly + 216, xmlOff);
    WriteBE64(koly + 224, xml.size());
    WriteBE64(koly + 492, totalSectors);

    std::ofstream f{path, std::ios::binary};
    f.write(reinterpret_cast<const char*>(dataFork.data()), dataFork.size());
    f.write(xml.data(), xml.size());
    f.write(reinterpret_cast<const char*>(koly), 512);
}

} // namespace

int main() {
    std::cout << "=== NoWare Apple macOS .dmg (UDIF koly + mish + Zlib UDZO + HFS+/APFS) Test ===\n";

    fs::path tmp = fs::temp_directory_path() / "noware_dmg_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 1. Build a 16 KB synthetic Apple HFS+ volume image
    std::vector<uint8_t> hfsVol(16384, 0);
    hfsVol[1024] = 'H'; hfsVol[1025] = '+'; // Apple HFS+ volume header signature!
    const char* marker = "NoWare macOS DMG Zlib UDZO Test Payload OK!";
    std::memcpy(hfsVol.data() + 4096, marker, std::strlen(marker));

    // 2. Test UDIF Zlib-compressed (UDZO) .dmg
    fs::path udzoPath = tmp / "macos_test_udzo.dmg";
    BuildSyntheticUdifDmg(udzoPath, true, hfsVol);

    std::string err;
    assert(noware::blk::DetectDiskFormat(udzoPath.wstring(), &err) == noware::blk::DiskFormat::Dmg);
    auto dev = noware::blk::OpenDisk(udzoPath.wstring(), true, noware::blk::DiskFormat::Auto, &err);
    assert(dev != nullptr);
    assert(dev->Info().format == noware::blk::DiskFormat::Dmg);
    assert(dev->Info().subtype == "Apple UDIF (UDZO zlib)");
    assert(dev->SizeBytes() == hfsVol.size());

    std::vector<uint8_t> rd(hfsVol.size(), 0);
    assert(dev->Read(0, rd.data(), rd.size(), &err));
    assert(rd == hfsVol);
    std::cout << "[PASS] Apple UDIF Zlib (UDZO) .dmg opened & decompressed byte-for-byte (" << dev->SizeBytes() << " bytes)\n";

    // 3. Test InspectDisk on UDZO .dmg -> detects Apple HFS+!
    noware::features::DiskInspection ins{};
    assert(noware::features::InspectDisk(udzoPath.wstring(), ins, &err));
    assert(ins.table_type.find("Apple HFS+") != std::string::npos);
    std::cout << "[PASS] InspectDisk(UDZO .dmg) -> " << ins.disk_info.subtype << " | " << ins.table_type << "\n";

    // 4. Test ConvertDisk (.dmg -> .raw)
    fs::path rawOut = tmp / "converted_from_dmg.raw";
    assert(noware::blk::ConvertDisk(udzoPath.wstring(), rawOut.wstring(), noware::blk::DiskFormat::Raw, false, &err));
    auto rawDev = noware::blk::OpenDisk(rawOut.wstring(), true, noware::blk::DiskFormat::Raw, &err);
    assert(rawDev != nullptr && rawDev->SizeBytes() == hfsVol.size());
    std::vector<uint8_t> rd2(hfsVol.size(), 0);
    assert(rawDev->Read(0, rd2.data(), rd2.size(), &err));
    assert(rd2 == hfsVol);
    std::cout << "[PASS] ConvertDisk(.dmg -> .raw) verified byte-for-byte!\n";

    // 5. Test Raw APFS .dmg (no koly trailer -> UDRW/APFS)
    std::vector<uint8_t> apfsVol(8192, 0);
    std::memcpy(apfsVol.data() + 32, "NXSB", 4); // Apple APFS Container Superblock!
    fs::path apfsPath = tmp / "macos_apfs_raw.dmg";
    {
        std::ofstream f{apfsPath, std::ios::binary};
        f.write(reinterpret_cast<const char*>(apfsVol.data()), apfsVol.size());
    }
    noware::features::DiskInspection apfsIns{};
    assert(noware::features::InspectDisk(apfsPath.wstring(), apfsIns, &err));
    assert(apfsIns.disk_info.format == noware::blk::DiskFormat::Dmg);
    assert(apfsIns.table_type.find("Apple APFS") != std::string::npos);
    std::cout << "[PASS] InspectDisk(Raw APFS .dmg) -> " << apfsIns.disk_info.subtype << " | " << apfsIns.table_type << "\n";

    dev.reset();
    rawDev.reset();
    fs::remove_all(tmp, ec);
    std::cout << "=== ALL APPLE MACOS DMG TESTS PASSED ===\n";
    return 0;
}
