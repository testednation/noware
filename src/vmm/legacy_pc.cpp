#include "noware/vmm.h"
#include <algorithm>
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
    uint8_t v = (uint8_t)(value & 0xFF);
    if (offset == 0x20) {
        if (v & 0x10) pic_icw_step_[0] = 1; // ICW1
    } else if (offset == 0x21) {
        if (pic_icw_step_[0] == 1) { pic_master_offset_ = v & 0xF8; pic_icw_step_[0] = 2; }
        else if (pic_icw_step_[0] == 2) { pic_icw_step_[0] = 3; }
        else if (pic_icw_step_[0] == 3) { pic_icw_step_[0] = 0; }
        else { pic_master_mask_ = v; }
    } else if (offset == 0xA0) {
        if (v & 0x10) pic_icw_step_[1] = 1; // ICW1
    } else if (offset == 0xA1) {
        if (pic_icw_step_[1] == 1) { pic_slave_offset_ = v & 0xF8; pic_icw_step_[1] = 2; }
        else if (pic_icw_step_[1] == 2) { pic_icw_step_[1] = 3; }
        else if (pic_icw_step_[1] == 3) { pic_icw_step_[1] = 0; }
        else { pic_slave_mask_ = v; }
    }
}

void InterruptController::SetIoApicRedir(uint32_t gsi, uint32_t lo) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (gsi < 24) ioapic_redir_lo_[gsi] = lo;
}

void InterruptController::SetIrqLine(uint32_t gsi, bool level) {
    std::function<void(uint32_t)> qcb;
    uint32_t qvec = 0;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (gsi < 24 && level) {
            uint32_t redir = ioapic_redir_lo_[gsi];
            uint32_t vec = redir & 0xFFu;
            if ((redir & (1u << 16)) == 0 && vec >= 0x20) {
                if (msi_queue_.size() < 64) {
                    bool dup = false;
                    for (uint32_t v : msi_queue_) if (v == vec) { dup = true; break; }
                    if (!dup) msi_queue_.push_back(vec);
                }
                qcb = on_queued_;
                qvec = vec;
            }
        }
        if (qvec == 0 && gsi < 32) {
            if (level) irq_bitmap_ |= (1u << gsi);
            else irq_bitmap_ &= ~(1u << gsi);
        }
    }
    if (qcb && qvec) qcb(qvec);
}

void InterruptController::TriggerMsi(uint64_t, uint32_t data) {
    std::function<void(uint32_t)> qcb;
    uint32_t vec = data & 0xFFu;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (msi_queue_.size() < 64) {
            bool dup = false;
            for (uint32_t v : msi_queue_) if (v == vec) { dup = true; break; }
            if (!dup) msi_queue_.push_back(vec);
        }
        qcb = on_queued_;
    }
    if (qcb && vec >= 0x10) qcb(vec);
}

bool InterruptController::HasPending() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!msi_queue_.empty()) return true;
    uint32_t unmasked = ((uint32_t)(uint8_t)(~pic_master_mask_)) | (((uint32_t)(uint8_t)(~pic_slave_mask_)) << 8);
    return (irq_bitmap_ & unmasked) != 0;
}

bool InterruptController::PopPendingVector(uint32_t& out_vector, uint32_t min_priority_class) {
    std::function<void(uint32_t)> dcb;
    bool got = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!msi_queue_.empty()) {
            // Intel APIC priority order: pick the HIGHEST-priority vector whose class (vec >> 4) > PPR class
            int best_idx = -1;
            uint32_t best_vec = 0;
            for (int i = 0; i < (int)msi_queue_.size(); ++i) {
                uint32_t v = msi_queue_[i];
                if ((v >> 4) > min_priority_class && (best_idx < 0 || v > best_vec)) {
                    best_idx = i;
                    best_vec = v;
                }
            }
            if (best_idx >= 0) {
                out_vector = best_vec;
                msi_queue_.erase(msi_queue_.begin() + best_idx);
                dcb = on_delivered_;
                got = true;
            }
        }
        if (!got && irq_bitmap_ != 0) {
            for (uint32_t i = 0; i < 16; ++i) {
                if (irq_bitmap_ & (1u << i)) {
                    bool masked = (i < 8) ? ((pic_master_mask_ & (1u << i)) != 0)
                                          : ((pic_slave_mask_ & (1u << (i - 8))) != 0);
                    if (masked) continue;
                    uint32_t vec = (i < 8) ? (pic_master_offset_ + i) : (pic_slave_offset_ + (i - 8));
                    if ((vec >> 4) <= min_priority_class) continue;
                    irq_bitmap_ &= ~(1u << i);
                    out_vector = vec;
                    dcb = on_delivered_;
                    got = true;
                    break;
                }
            }
        }
    }
    if (got && dcb) dcb(out_vector);
    return got;
}

PitCmosPs2::PitCmosPs2(IIrqSink* irq, uint64_t ram_bytes, int rtc_offset_years)
    : irq_(irq), ram_bytes_(ram_bytes), rtc_offset_years_(rtc_offset_years) {}

void PitCmosPs2::PushScancode(uint8_t sc) {
    std::lock_guard<std::mutex> lk(mtx_);
    kbd_fifo_.push_back(sc);
    if (irq_) irq_->SetIrqLine(1, true);
}

void PitCmosPs2::PushMouseEvent(int dx, int dy, uint8_t buttons, int wheel) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!mouse_reporting_) return;
    if (mouse_fifo_.size() > 60) return;
    int cdx = std::clamp(dx, -127, 127);
    int cdy = std::clamp(-dy, -127, 127); // PS/2 Y-axis is inverted relative to Win32 screen Y
    uint8_t hdr = 0x08u | (buttons & 0x07u);
    if (cdx < 0) hdr |= 0x10u;
    if (cdy < 0) hdr |= 0x20u;
    mouse_fifo_.push_back(hdr);
    mouse_fifo_.push_back((uint8_t)(cdx & 0xFF));
    mouse_fifo_.push_back((uint8_t)(cdy & 0xFF));
    if (mouse_id_ == 3) {
        int cdz = std::clamp(-wheel, -7, 7);
        mouse_fifo_.push_back((uint8_t)(cdz & 0xFF));
    }
    if (irq_) irq_->SetIrqLine(12, true);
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
            if (irq_ && !kbd_fifo_.empty()) irq_->SetIrqLine(1, true);
            else if (irq_ && !mouse_fifo_.empty()) irq_->SetIrqLine(12, true);
            return sc;
        }
        if (!mouse_fifo_.empty()) {
            uint8_t mb = mouse_fifo_.front();
            mouse_fifo_.erase(mouse_fifo_.begin());
            if (irq_ && !mouse_fifo_.empty()) irq_->SetIrqLine(12, true);
            return mb;
        }
        return 0;
    }
    if (offset == 0x61) {
        port61_ ^= 0x30; // Toggle refresh & timer2 OUT bit so BIOS/OVMF PIT calibration loops finish!
        return port61_;
    }
    if (offset == 0x64) {
        if (!kbd_fifo_.empty()) return 0x11;   // OBF=1, keyboard data
        if (!mouse_fifo_.empty()) return 0x31; // OBF=1 | AUXB=1 (0x20), PS/2 mouse data!
        return 0x10;
    }
    if (offset == 0x92) {
        return a20_;
    }
    if (offset == 0x71) {
        uint64_t low_above_16m = (ram_bytes_ > 16ULL * 1024 * 1024)
                               ? ((std::min<uint64_t>(ram_bytes_, 0xC0000000ULL) - 16ULL * 1024 * 1024) / 65536ULL)
                               : 0;
        std::time_t now = std::time(nullptr) +
            (std::time_t)rtc_offset_years_ * 365LL * 24 * 3600; // rtc-skew fault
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
            case 0x5F: return 0; // smp_cpus - 1 (0 -> 1 active BSP vCPU so OVMF MpInitLib boots instantly!)
            default: return 0;
        }
    }
    return 0;
}

void PitCmosPs2::Write(uint64_t offset, uint32_t, uint64_t value) {
    std::lock_guard<std::mutex> lk(mtx_);
    uint8_t v = (uint8_t)(value & 0xFF);
    if (offset == 0x70) cmos_index_ = v;
    else if (offset == 0x71) {
        uint8_t reg = cmos_index_ & 0x7F;
        if (reg == 0x0A) cmos_reg_a_ = v & 0x7F;
        else if (reg == 0x0B) cmos_reg_b_ = v;
    }
    else if (offset == 0x61) port61_ = v;
    else if (offset == 0x92) a20_ = v | 0x02;
    else if (offset == 0x64) {
        // Intel 8042 PS/2 Keyboard + Auxiliary Mouse Controller Commands
        ps2_cmd_ = 0;
        if (v == 0xAA) { kbd_fifo_.push_back(0x55); }          // Controller Self-Test OK
        else if (v == 0xAB) { kbd_fifo_.push_back(0x00); }     // Keyboard Interface Test OK
        else if (v == 0xA9) { kbd_fifo_.push_back(0x00); }     // Aux Mouse Interface Test OK
        else if (v == 0xA8) { mouse_reporting_ = true; }       // Enable Aux Mouse
        else if (v == 0xA7) { mouse_reporting_ = false; }      // Disable Aux Mouse
        else if (v == 0x20) { kbd_fifo_.push_back(ps2_cfg_); } // Read Controller Config Byte
        else if (v == 0x60 || v == 0xD1 || v == 0xD4) { ps2_cmd_ = v; } // Next 0x60 byte is param / aux mouse
        else if (v == 0xD0) { kbd_fifo_.push_back(0x03); }     // Read Output Port (A20 enabled)
    } else if (offset == 0x60) {
        if (ps2_cmd_ == 0x60) { ps2_cfg_ = v; ps2_cmd_ = 0; }
        else if (ps2_cmd_ == 0xD1) { ps2_cmd_ = 0; }
        else if (ps2_cmd_ == 0xD4) {
            // Aux PS/2 Mouse Command (response queued into mouse_fifo_ with IRQ 12!)
            ps2_cmd_ = 0;
            if (mouse_expect_param_) {
                mouse_expect_param_ = false;
                if (mouse_param_cmd_ == 0xF3) {
                    // IntelliMouse scroll wheel magic sequence: 200, 100, 80 -> ID = 3
                    mouse_rate_hist_[0] = mouse_rate_hist_[1];
                    mouse_rate_hist_[1] = mouse_rate_hist_[2];
                    mouse_rate_hist_[2] = v;
                    if (mouse_rate_hist_[0] == 200 && mouse_rate_hist_[1] == 100 && mouse_rate_hist_[2] == 80) {
                        mouse_id_ = 3;
                    }
                }
                mouse_fifo_.push_back(0xFA);
            } else if (v == 0xFF) {
                mouse_id_ = 0;
                mouse_rate_hist_[0] = mouse_rate_hist_[1] = mouse_rate_hist_[2] = 0;
                mouse_fifo_.push_back(0xFA); mouse_fifo_.push_back(0xAA); mouse_fifo_.push_back(0x00);
            } else if (v == 0xF2) {
                mouse_fifo_.push_back(0xFA); mouse_fifo_.push_back(mouse_id_);
            } else if (v == 0xF3 || v == 0xE8) {
                mouse_expect_param_ = true; mouse_param_cmd_ = v;
                mouse_fifo_.push_back(0xFA);
            } else if (v == 0xE9) {
                mouse_fifo_.push_back(0xFA); mouse_fifo_.push_back(mouse_reporting_ ? 0x20 : 0x00);
                mouse_fifo_.push_back(0x02); mouse_fifo_.push_back(100);
            } else if (v == 0xF4) {
                mouse_reporting_ = true; mouse_fifo_.push_back(0xFA);
            } else if (v == 0xF5) {
                mouse_reporting_ = false; mouse_fifo_.push_back(0xFA);
            } else if (v == 0xF6) {
                mouse_id_ = 0; mouse_reporting_ = false; mouse_fifo_.push_back(0xFA);
            } else {
                mouse_fifo_.push_back(0xFA);
            }
            if (irq_) irq_->SetIrqLine(12, true);
        }
        else if (v == 0xFF) { kbd_fifo_.push_back(0xFA); kbd_fifo_.push_back(0xAA); } // Reset + BAT OK
        else if (v == 0xF2) { kbd_fifo_.push_back(0xFA); kbd_fifo_.push_back(0xAB); kbd_fifo_.push_back(0x83); } // Identify MF2 kbd
        else if (v == 0xEE) { kbd_fifo_.push_back(0xEE); }     // Echo
        else { kbd_fifo_.push_back(0xFA); }                    // ACK (0xF4 enable, 0xF5 disable, 0xED LEDs, 0xF0 scancode set, 0xF3 typematic)
    }
}

} // namespace noware::vmm
