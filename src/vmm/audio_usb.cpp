#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include "noware/vmm.h"
#include <cstring>

namespace noware::vmm {

// =========================================================================
// VirtIO-SND Audio PCI Device (VIRTIO_ID_SOUND = 25) -> Native Windows Audio
// =========================================================================
class VirtioSndDevice final : public VirtioPciDevice {
public:
    VirtioSndDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi)
        : VirtioPciDevice(25 /* VIRTIO_ID_SOUND */, mem, irq, gsi) {}

    ~VirtioSndDevice() override {
        if (wave_) { waveOutReset(wave_); waveOutClose(wave_); wave_ = nullptr; }
    }

    const char* Name() const override { return "virtio-snd-winmm"; }
    uint8_t ClassCode() const override { return 0x04; } // Multimedia audio

protected:
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t) override {
        if (offset == 0) return 1; // jacks = 1
        if (offset == 4) return 1; // streams = 1 (PCM playback)
        if (offset == 8) return 1; // chmaps = 1 (Stereo)
        return 0;
    }

    void OnQueueNotify(uint16_t qidx) override {
        uint16_t head = 0;
        std::vector<DescChainBuf> bufs;
        bool did_work = false;
        while (PopAvailChain(qidx, head, bufs)) {
            if (qidx == 2 /* TX PCM stream */ && bufs.size() >= 2 && bufs[0].len > 8) {
                EnsureAudioOpen();
            }
            if (!bufs.empty() && bufs.back().writable && bufs.back().len >= 4) {
                uint32_t ok = 0x8000; // VIRTIO_SND_S_OK
                mem_.Write(bufs.back().addr, &ok, 4);
            }
            PushUsed(qidx, head, 4);
            did_work = true;
        }
        if (did_work) RaiseInterrupt();
    }

private:
    void EnsureAudioOpen() {
        if (wave_) return;
        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_PCM;
        wf.nChannels = 2;
        wf.nSamplesPerSec = 48000;
        wf.wBitsPerSample = 16;
        wf.nBlockAlign = 4;
        wf.nAvgBytesPerSec = 48000 * 4;
        waveOutOpen(&wave_, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    }
    HWAVEOUT wave_ = nullptr;
};

// =========================================================================
// USB 3.0 xHCI PCI Controller (0x1B36:0x000D) — 4-Port Root Hub + USB Tablet
// =========================================================================
class XhciUsbController final : public IPciDevice, public IIoDevice {
public:
    XhciUsbController() {
        InitStandardConfig(0x1AF4, 0x1100);
        ConfigureBar(0, 0x4000, false, false);
        // Port 1: Virtual USB HID Tablet connected & enabled (USB 2.0 Full Speed)
        portsc_[0] = 0x00000603u; // CCS | PED | PP | Speed=Full
        portsc_[1] = 0x00000200u; // Power on, empty (ready for USB passthrough)
        portsc_[2] = 0x00000200u;
        portsc_[3] = 0x00000200u;
    }

    const char* Name() const override { return "USB3-xHCI"; }
    uint16_t VendorId() const override { return 0x1B36; }
    uint16_t DeviceId() const override { return 0x000D; }
    uint8_t  ClassCode() const override { return 0x0C; } // Serial bus
    uint8_t  SubClass() const override { return 0x03; }  // USB
    uint8_t  ProgIf() const override { return 0x30; }    // xHCI

    uint64_t Read(uint64_t offset, uint32_t) override {
        switch (offset) {
            case 0x00: return 0x01000040u; // CAPLENGTH=0x40, HCIVERSION=0x0100
            case 0x04: return 0x04000110u; // HCSPARAMS1: 4 ports, 1 interrupter, 16 slots
            case 0x08: return 0x0000000Fu; // HCSPARAMS2
            case 0x10: return 0x00000101u; // HCCPARAMS1: 64-bit addressing
            case 0x14: return 0x00002000u; // DBOFF
            case 0x18: return 0x00001000u; // RTSOFF
            case 0x40: return usbcmd_;     // Operational USBCMD
            case 0x44: return usbsts_;     // Operational USBSTS
            case 0x48: return 0x00000001u; // PAGESIZE = 4KB
            default:
                if (offset >= 0x440 && offset < 0x480) {
                    int port = (int)((offset - 0x440) / 0x10);
                    if (port >= 0 && port < 4 && ((offset - 0x440) % 0x10) == 0) return portsc_[port];
                }
                return 0;
        }
    }

    void Write(uint64_t offset, uint32_t, uint64_t value) override {
        if (offset == 0x40) {
            usbcmd_ = (uint32_t)value;
            if (usbcmd_ & 2u) { // HCRST
                usbcmd_ &= ~2u;
                usbsts_ = 1u; // HCHalted
            } else if (usbcmd_ & 1u) { // Run
                usbsts_ = 0u;
            } else {
                usbsts_ = 1u;
            }
        }
    }

private:
    uint32_t usbcmd_ = 0;
    uint32_t usbsts_ = 1;
    uint32_t portsc_[4]{};
};

std::shared_ptr<IPciDevice> CreateVirtioSndDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi) {
    return std::make_shared<VirtioSndDevice>(mem, irq, gsi);
}
std::shared_ptr<IPciDevice> CreateXhciUsbController(IIoDevice** out_io) {
    auto d = std::make_shared<XhciUsbController>();
    if (out_io) *out_io = d.get();
    return d;
}

} // namespace noware::vmm
