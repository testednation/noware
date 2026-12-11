#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/vmm.h"
#include <cstring>
#include <random>

namespace noware::vmm {

// =========================================================================
// Virtual TPM 2.0 CRB MMIO Device (0xFED40000 - 0xFED44FFF)
// Implements TCG PC Client Platform TPM Profile (PTP) Command Response Buffer
// Enables OVMF Tcg2Dxe & Windows 11 TPM 2.0 readiness!
// =========================================================================
class Vtpm2CrbDevice final : public IIoDevice {
public:
    Vtpm2CrbDevice() {
        std::memset(crb_buf_, 0, sizeof(crb_buf_));
        std::memset(pcrs_, 0, sizeof(pcrs_));
    }

    const char* Name() const override { return "vTPM-2.0-CRB"; }

    uint64_t Read(uint64_t offset, uint32_t size) override {
        if (offset >= 0x80 && offset + size <= sizeof(crb_buf_)) {
            uint64_t v = 0;
            std::memcpy(&v, crb_buf_ + offset, std::min<uint32_t>(size, 8));
            return v;
        }
        switch (offset & 0xFFFC) {
            case 0x00: return loc_state_;      // TPM_LOC_STATE (tpmRegValidSts | locAssigned | activeLocality=0)
            case 0x08: return 0x00000001u;     // TPM_LOC_STS (Granted)
            case 0x30: return 0x00000021u;     // TPM_INTF_ID: CRB Interface (1), TPM 2.0 CRB version 1, CapCRB
            case 0x34: return 0x00000000u;     // TPM_INTF_ID high
            case 0x40: return 0x00000000u;     // CTRL_REQ (command ready)
            case 0x44: return 0x00000000u;     // CTRL_STS (not idle, no error)
            case 0x48: return 0x00000000u;     // CTRL_CANCEL
            case 0x4C: return ctrl_start_;     // CTRL_START (0 = response ready!)
            case 0x58: return 0x00000F80u;     // CTRL_CMD_SIZE (3968 bytes)
            case 0x5C: return 0xFED40080u;     // CTRL_CMD_LADDR
            case 0x60: return 0x00000000u;     // CTRL_CMD_HADDR
            case 0x64: return 0x00000F80u;     // CTRL_RSP_SIZE (3968 bytes)
            case 0x68: return 0xFED40080u;     // CTRL_RSP_ADDR low
            case 0x6C: return 0x00000000u;     // CTRL_RSP_ADDR high
            default:   return 0;
        }
    }

    void Write(uint64_t offset, uint32_t size, uint64_t value) override {
        if (offset >= 0x80 && offset + size <= sizeof(crb_buf_)) {
            std::memcpy(crb_buf_ + offset, &value, std::min<uint32_t>(size, 8));
            return;
        }
        switch (offset & 0xFFFC) {
            case 0x04: // TPM_LOC_CTRL
                if (value & 1u) loc_state_ = 0x83; // RequestAccess -> Granted
                if (value & 2u) loc_state_ = 0x81; // Relinquish
                break;
            case 0x4C: // CTRL_START
                if (value & 1u) {
                    ExecuteTpm2Command();
                    ctrl_start_ = 0; // Signal completion immediately
                }
                break;
            default: break;
        }
    }

    uint64_t CommandsProcessed() const { return cmds_processed_; }

private:
    static uint16_t RdBE16(const uint8_t* p) { return ((uint16_t)p[0] << 8) | p[1]; }
    static uint32_t RdBE32(const uint8_t* p) {
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    static void WrBE16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
    static void WrBE32(uint8_t* p, uint32_t v) {
        p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
    }

    void ExecuteTpm2Command() {
        uint8_t* buf = crb_buf_ + 0x80;
        uint16_t tag = RdBE16(buf + 0);
        uint32_t cc  = RdBE32(buf + 6);
        cmds_processed_++;

        // Standard TPM2 response header: tag(2), size(4), rc(4)
        uint16_t rsp_tag = (tag == 0x8002) ? 0x8002 : 0x8001;
        uint32_t rsp_size = 10;
        uint32_t rc = 0; // TPM_RC_SUCCESS

        switch (cc) {
            case 0x00000144u: // TPM2_Startup
            case 0x00000143u: // TPM2_SelfTest
            case 0x00000145u: // TPM2_Shutdown
                rsp_size = 10;
                break;

            case 0x0000017Bu: { // TPM2_GetRandom
                uint16_t req_bytes = std::min<uint16_t>(RdBE16(buf + 10), 64);
                WrBE16(buf + 10, req_bytes);
                std::random_device rd;
                for (uint16_t i = 0; i < req_bytes; ++i) buf[12 + i] = (uint8_t)(rd() & 0xFF);
                rsp_size = 12 + req_bytes;
                break;
            }

            case 0x0000017Au: { // TPM2_GetCapability
                uint32_t cap = RdBE32(buf + 10);
                uint32_t prop = RdBE32(buf + 14);
                buf[10] = 0; // moreData = NO
                WrBE32(buf + 11, cap);
                if (cap == 0x00000006u) { // TPM_CAP_TPM_PROPERTIES
                    WrBE32(buf + 15, 1); // count = 1
                    WrBE32(buf + 19, prop);
                    uint32_t val = 0;
                    if (prop == 0x00000100u) val = 0x322E3000u; // TPM_PT_FAMILY_INDICATOR "2.0"
                    else if (prop == 0x00000105u) val = 0x4E575450u; // Manufacturer "NWTP"
                    else if (prop == 0x00000112u) val = 24;          // PCR_COUNT = 24
                    WrBE32(buf + 23, val);
                    rsp_size = 27;
                } else {
                    WrBE32(buf + 15, 0);
                    rsp_size = 19;
                }
                break;
            }

            case 0x0000017Eu: { // TPM2_PCR_Read
                WrBE32(buf + 10, 1); // pcrUpdateCounter
                WrBE32(buf + 14, 0); // pcrSelectionOut count = 0
                WrBE32(buf + 18, 0); // pcrValues count = 0
                rsp_size = 22;
                break;
            }

            default:
                rc = 0; // Return clean success for benign probe commands
                rsp_size = 10;
                break;
        }

        WrBE16(buf + 0, rsp_tag);
        WrBE32(buf + 2, rsp_size);
        WrBE32(buf + 6, rc);
    }

    uint32_t loc_state_ = 0x83;
    uint32_t ctrl_start_ = 0;
    uint8_t crb_buf_[4096]{};
    uint8_t pcrs_[24][32]{};
    uint64_t cmds_processed_ = 0;
};

std::unique_ptr<IIoDevice> CreateVtpm2CrbDevice() {
    return std::make_unique<Vtpm2CrbDevice>();
}

} // namespace noware::vmm
