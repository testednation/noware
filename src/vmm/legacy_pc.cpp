#include "noware/vmm.h"
#include <ctime>

namespace noware::vmm {

Uart16550::Uart16550(IIrqSink* irq, uint32_t gsi) : irq_(irq), gsi_(gsi) {}

void Uart16550::PushRxByte(uint8_t b) {
    std::lock_guard<std::mutex> lk(mtx_);
    rx_fifo_.push_back(b);
    if (irq_ && (ier_ & 0x01)) irq_->SetIrqLine(gsi_, true);
}

uint64_t Uart16550::Read(uint64_t offset, uint32_t) {
    std::lock_guard<std::mutex> lk(mtx_);
    switch (offset & 7) {
        case 0: // RBR / DLL
            if (lcr_ & 0x80) return dll_;
            if (!rx_fifo_.empty()) {
                uint8_t b = rx_fifo_.front();
                rx_fifo_.erase(rx_fifo_.begin());
                return b;
            }
            return 0;
        case 1: return (lcr_ & 0x80) ? dlm_ : ier_;
        case 2: // IIR
            if (!rx_fifo_.empty() && (ier_ & 0x01)) return 0x04;
            if (ier_ & 0x02) return 0x02;
            return 0x01;
        case 3: return lcr_;
        case 4: return mcr_;
        case 5: // LSR: TX empty + TX holding empty | data ready if RX non-empty
            return 0x60 | (!rx_fifo_.empty() ? 0x01 : 0x00);
        case 6: return 0xB0; // MSR: CTS | DSR | DCD
        case 7: return scr_;
    }
    return 0;
}

void Uart16550::Write(uint64_t offset, uint32_t, uint64_t value) {
    uint8_t v = (uint8_t)(value & 0xFF);
    TxCallback cb;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        switch (offset & 7) {
            case 0:
                if (lcr_ & 0x80) { dll_ = v; return; }
                cb = tx_cb_;
                break;
            case 1:
                if (lcr_ & 0x80) dlm_ = v;
                else ier_ = v;
                return;
            case 3: lcr_ = v; return;
            case 4: mcr_ = v; return;
            case 7: scr_ = v; return;
            default: return;
        }
    }
    if (cb) cb((char)v);
}

uint64_t InterruptController::Read(uint64_t offset, uint32_t) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (offset == 0x21) return pic_master_mask_;
    if (offset == 0xA1) return pic_slave_mask_;
    return 0;
}

void InterruptController::Write(uint64_t offset, uint32_t, uint64_t value) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (offset == 0x21) pic_master_mask_ = (uint8_t)value;
    else if (offset == 0xA1) pic_slave_mask_ = (uint8_t)value;
}

void InterruptController::SetIrqLine(uint32_t gsi, bool level) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (gsi < 32) {
        if (level) irq_bitmap_ |= (1u << gsi);
        else irq_bitmap_ &= ~(1u << gsi);
    }
}

void InterruptController::TriggerMsi(uint64_t, uint32_t data) {
    std::lock_guard<std::mutex> lk(mtx_);
    msi_queue_.push_back(data & 0xFFu);
}

bool InterruptController::PopPendingVector(uint32_t& out_vector) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!msi_queue_.empty()) {
        out_vector = msi_queue_.front();
        msi_queue_.erase(msi_queue_.begin());
        return true;
    }
    if (irq_bitmap_ != 0) {
        for (uint32_t i = 0; i < 16; ++i) {
            if (irq_bitmap_ & (1u << i)) {
                irq_bitmap_ &= ~(1u << i);
                out_vector = (i < 8) ? (pic_master_offset_ + i) : (pic_slave_offset_ + (i - 8));
                return true;
            }
        }
    }
    return false;
}

PitCmosPs2::PitCmosPs2(IIrqSink* irq, uint64_t ram_bytes) : irq_(irq), ram_bytes_(ram_bytes) {}

void PitCmosPs2::PushScancode(uint8_t sc) {
    std::lock_guard<std::mutex> lk(mtx_);
    kbd_fifo_.push_back(sc);
    if (irq_) irq_->SetIrqLine(1, true);
}

static uint8_t ToBcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

uint64_t PitCmosPs2::Read(uint64_t offset, uint32_t) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (offset == 0x40 || offset == 0x41 || offset == 0x42) {
        pit_counter_ -= 0x100;
        return pit_counter_ & 0xFF;
    }
    if (offset == 0x60) {
        if (!kbd_fifo_.empty()) {
            uint8_t sc = kbd_fifo_.front();
            kbd_fifo_.erase(kbd_fifo_.begin());
            return sc;
        }
        return 0;
    }
    if (offset == 0x61) {
        port61_ ^= 0x30; // Toggle refresh & timer2 OUT bit so BIOS/OVMF PIT calibration loops finish!
        return port61_;
    }
    if (offset == 0x64) {
        return kbd_fifo_.empty() ? 0x10 : 0x11;
    }
    if (offset == 0x92) {
        return a20_;
    }
    if (offset == 0x71) {
        uint64_t low_above_16m = (ram_bytes_ > 16ULL * 1024 * 1024)
                               ? ((std::min<uint64_t>(ram_bytes_, 0xC0000000ULL) - 16ULL * 1024 * 1024) / 65536ULL)
                               : 0;
        std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_s(&tm, &now);
        switch (cmos_index_ & 0x7F) {
            case 0x00: return ToBcd(tm.tm_sec);
            case 0x02: return ToBcd(tm.tm_min);
            case 0x04: return ToBcd(tm.tm_hour);
            case 0x07: return ToBcd(tm.tm_mday);
            case 0x08: return ToBcd(tm.tm_mon + 1);
            case 0x09: return ToBcd(tm.tm_year % 100);
            case 0x0A: return cmos_reg_a_ & 0x7F; // UIP=0 (not updating)
            case 0x0B: return cmos_reg_b_;        // 24-hour BCD mode
            case 0x0C: return 0x00;               // Status C
            case 0x0D: return 0x80;               // Status D: VRT=1 (CMOS battery & time valid!)
            case 0x0F: return 0x00; // Normal boot (not S3 resume)
            case 0x15: return 0x80; // Base memory 640KB low
            case 0x16: return 0x02; // Base memory 640KB high
            case 0x30: case 0x17: return 0x00;
            case 0x31: case 0x18: return 0x3C; // 15MB above 1MB
            case 0x32: return ToBcd((tm.tm_year + 1900) / 100); // Century BCD (0x20)
            case 0x34: return low_above_16m & 0xFF;
            case 0x35: return (low_above_16m >> 8) & 0xFF;
            case 0x5B: case 0x5C: case 0x5D: return 0; // Above-4GB RAM (0 for <3GB)
            case 0x5F: return 1; // 1 extra CPU indicator = 0 -> 1..2 CPUs
            default: return 0;
        }
    }
    return 0;
}

void PitCmosPs2::Write(uint64_t offset, uint32_t, uint64_t value) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (offset == 0x70) cmos_index_ = (uint8_t)value;
    else if (offset == 0x71) {
        uint8_t reg = cmos_index_ & 0x7F;
        if (reg == 0x0A) cmos_reg_a_ = (uint8_t)value & 0x7F;
        else if (reg == 0x0B) cmos_reg_b_ = (uint8_t)value;
    }
    else if (offset == 0x61) port61_ = (uint8_t)value;
    else if (offset == 0x92) a20_ = (uint8_t)value | 0x02;
}

} // namespace noware::vmm
