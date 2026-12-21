// NVMe 1.4 controller model (1B36:0010, class 010802, prog-if 02).
//
// Admin queue + up to 4 I/O queue pairs, one namespace (512-byte LBAs),
// PRP DMA only (SGLS = 0). Interrupts: MSI-X (5 vectors, per-CQ IV) when
// the guest enables it, level INTx otherwise. Commands execute
// synchronously on the SQ tail
// doorbell write, under the device mutex; there is no async completion
// path, which shapes a few documented simplifications below (Abort is a
// no-op success, Async Event Request completes immediately, a full CQ
// overwrites instead of back-pressuring).
//
// Portable C++20, no OS headers. All guest structures are encoded /
// decoded little-endian explicitly.

#include "noware/devices.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace noware::vmm {
namespace {

// ---- Completion status field -------------------------------------------
// Stored as the 16-bit field that occupies CQE DW3[31:16] with bit 0
// (the phase slot) left zero: SC in bits 1..8, SCT in bits 9..11,
// DNR in bit 15. PostCqe ORs in the phase bit, so on the wire
// DW3 = CID | phase<<16 | SC<<17 | SCT<<25 | DNR<<31, per spec.
constexpr uint16_t Status(uint8_t sc, uint8_t sct = 0) {
    return static_cast<uint16_t>((static_cast<uint16_t>(sc) << 1) |
                                 (static_cast<uint16_t>(sct) << 9));
}
constexpr uint16_t kOk = Status(0x00);
// Generic status codes (SCT = 0).
constexpr uint16_t kInvalidOpcode    = Status(0x01);
constexpr uint16_t kInvalidField     = Status(0x02);
constexpr uint16_t kDataXferError    = Status(0x04);
constexpr uint16_t kInternalError    = Status(0x06);
constexpr uint16_t kInvalidNamespace = Status(0x0B);
constexpr uint16_t kLbaOutOfRange    = Status(0x80);
constexpr uint16_t kCompareFailure   = Status(0x85);
// Admin command-specific status codes (SCT = 1).
constexpr uint16_t kCqInvalid        = Status(0x00, 1);
constexpr uint16_t kInvalidQueueId   = Status(0x01, 1);
constexpr uint16_t kInvalidQueueSize = Status(0x02, 1);
constexpr uint16_t kInvalidLogPage   = Status(0x09, 1);
constexpr uint16_t kInvalidQueueDel  = Status(0x0C, 1);

constexpr uint32_t kSectorSize = 512;
constexpr uint16_t kMaxQueueEntries = 1024; // CAP.MQES (1023) + 1

uint64_t Sqe64(const uint32_t sqe[16], int dw) {
    return static_cast<uint64_t>(sqe[dw]) |
           (static_cast<uint64_t>(sqe[dw + 1]) << 32);
}

void Put16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
void Put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void Put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
// 128-bit little-endian field (TNVMCAP / NVMCAP): value fits in 64 bits.
void Put128(uint8_t* p, uint64_t v) {
    Put64(p, v);
    Put64(p + 8, 0);
}
// ASCII identify strings are space-padded to the field width.
void PutString(uint8_t* p, size_t width, const char* s) {
    std::memset(p, ' ', width);
    std::memcpy(p, s, std::min(width, std::strlen(s)));
}

} // namespace

NvmeController::NvmeController(GuestMemory& mem, IIrqSink& irq, uint32_t gsi,
                               std::unique_ptr<blk::IBlockDevice> disk)
    : mem_(mem), irq_(irq), gsi_(gsi),
      // 5 MSI-X vectors (0 = admin CQ, 1..4 = I/O CQs by programmed
      // IV); table/PBA in BAR0 above the doorbells (0x1000..).
      msix_(5, 0, 0x2000, 0x2100),
      disk_(std::move(disk)) {
    InitStandardConfig(0x1B36, 0x0010); // subsystem vendor/id mirror VID/DID
    cfg_[0x08] = 1;                     // revision ID
    cfg_[0x3C] = static_cast<uint8_t>(gsi & 0xFF); // interrupt line
    // BAR0: 64-bit 16 KiB MMIO (controller regs + doorbells at 0x1000,
    // MSI-X table at 0x2000, PBA at 0x2100); BAR1 is the upper dword,
    // so the BAR can be placed above 4 GiB. IPciDevice handles the
    // pair: probe masks (BAR0 mask|4, BAR1 all-ones for 16 KiB),
    // either-order address writes, full 64-bit OnBarMapped.
    ConfigureBar(0, 0x4000, false, true);
    msix_.SetSink(&irq_);
    InstallMsiX(&msix_);
}

void NvmeController::OnMsiXChanged() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (msix_.Enabled()) {
        // Completions already sitting in a CQ when MSI-X was enabled
        // raise their CQ's vector now.
        auto check = [this](const Queue& cq) {
            if (!cq.exists || cq.size == 0) return;
            uint16_t pending = static_cast<uint16_t>(
                (cq.tail + cq.size - cq.head) % cq.size);
            if (pending != 0) RaiseMsixForCqLocked(cq);
        };
        check(admin_cq_);
        for (int i = 1; i <= kMaxIoQueues; ++i) check(io_cq_[i]);
    }
    UpdateIrqLocked(); // drops INTx while MSI-X is enabled
}

void NvmeController::RaiseMsixForCqLocked(const Queue& cq) {
    // Caller holds mtx_. No-op unless MSI-X is enabled, the CQ has
    // interrupts enabled (IEN), its vector is in range, and INTMS does
    // not mask it. A masked MSI-X vector lands in the PBA pending bit.
    if (!msix_.Enabled() || !cq.irq_enabled) return;
    if (cq.irq_vector >= msix_.VectorCount()) return;
    if (cq.irq_vector < 32 && (int_mask_ & (1u << cq.irq_vector))) return;
    msix_.Raise(cq.irq_vector, irq_);
}

void NvmeController::OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) {
    BarMapCallback cb;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        cb = bar_cb_;
    }
    if (cb) cb(bar_index, addr, size, is_io);
}

void NvmeController::AttachDisk(std::unique_ptr<blk::IBlockDevice> disk) {
    std::lock_guard<std::mutex> lk(mtx_);
    disk_ = std::move(disk);
}

uint32_t NvmeController::PageSize() const {
    // CC.MPS (bits 7..10): page size = 2^(12+MPS). CAP advertises
    // MPSMIN = MPSMAX = 0 (4 KiB only), but honour whatever MPS the
    // guest programmed so PRP walks match its queue/data layout.
    return 1u << (12 + ((cc_ >> 7) & 0xF));
}

void NvmeController::SetEnabled(bool en) {
    // Caller holds mtx_; cc_ already holds the new CC value.
    if (en) {
        // Admin queues come up from AQA/ASQ/ACQ; I/O queues start deleted.
        admin_sq_ = Queue{};
        admin_sq_.exists = true;
        admin_sq_.is_cq = false;
        admin_sq_.qid = 0;
        admin_sq_.size = static_cast<uint16_t>((aqa_ & 0xFFF) + 1);
        admin_sq_.addr = asq_;
        admin_sq_.cqid = 0;

        admin_cq_ = Queue{};
        admin_cq_.exists = true;
        admin_cq_.is_cq = true;
        admin_cq_.qid = 0;
        admin_cq_.size = static_cast<uint16_t>(((aqa_ >> 16) & 0xFFF) + 1);
        admin_cq_.addr = acq_;
        admin_cq_.phase = 1;
        admin_cq_.irq_enabled = true;
        admin_cq_.irq_vector = 0;

        for (int i = 1; i <= kMaxIoQueues; ++i) {
            io_sq_[i] = Queue{};
            io_cq_[i] = Queue{};
        }
        ready_ = true;
    } else {
        // Controller reset: RDY drops, all queues (admin + I/O) deleted,
        // feature state back to defaults.
        ready_ = false;
        admin_sq_ = Queue{};
        admin_cq_ = Queue{};
        for (int i = 1; i <= kMaxIoQueues; ++i) {
            io_sq_[i] = Queue{};
            io_cq_[i] = Queue{};
        }
        std::memset(features_, 0, sizeof(features_));
        std::memset(feature_set_, 0, sizeof(feature_set_));
    }
    UpdateIrqLocked();
}

void NvmeController::UpdateIrqLocked() {
    if (msix_.Enabled()) {
        // MSI-X mode: completions raise per-CQ vectors from PostCqe;
        // the INTx line stays deasserted.
        irq_.SetIrqLine(gsi_, false);
        return;
    }
    // Level INTx: asserted iff some CQ has unconsumed completions, its
    // IEN is set, and its vector is not masked in INTMS. INTMS covers
    // vectors 0..31; a CQ programmed with IV >= 32 cannot be masked
    // through INTMS and is treated as unmasked.
    bool asserted = false;
    auto check = [&](const Queue& cq) {
        if (!cq.exists || cq.size == 0 || !cq.irq_enabled) return;
        if (cq.irq_vector < 32 && (int_mask_ & (1u << cq.irq_vector))) return;
        uint16_t pending = static_cast<uint16_t>(
            (cq.tail + cq.size - cq.head) % cq.size);
        if (pending != 0) asserted = true;
    };
    check(admin_cq_);
    for (int i = 1; i <= kMaxIoQueues; ++i) check(io_cq_[i]);
    irq_.SetIrqLine(gsi_, asserted);
}

void NvmeController::PostCqe(Queue& cq, uint32_t dw0, uint16_t sq_head,
                             uint16_t sqid, uint16_t cid, uint16_t status_field) {
    if (!cq.exists || cq.size == 0) return;
    uint8_t cqe[16]{};
    Put32(cqe + 0, dw0);
    Put32(cqe + 4, 0);
    Put32(cqe + 8, static_cast<uint32_t>(sq_head) |
                       (static_cast<uint32_t>(sqid) << 16));
    Put32(cqe + 12, static_cast<uint32_t>(cid) |
                        (static_cast<uint32_t>(cq.phase) << 16) |
                        (static_cast<uint32_t>(status_field) << 16));
    // A full CQ (next tail == guest head) is overwritten rather than
    // back-pressured: execution is synchronous and the guest drains via
    // the head doorbell between submissions, so a conforming guest
    // never fills the ring. Pending-count IRQ logic then reads the
    // ring as empty until the next post -- acceptable for this model.
    mem_.Write(cq.addr + static_cast<uint64_t>(cq.tail) * 16, cqe, sizeof(cqe));
    if (++cq.tail >= cq.size) {
        cq.tail = 0;
        cq.phase ^= 1;
    }
    RaiseMsixForCqLocked(cq); // MSI-X vector for this CQ, when enabled
    UpdateIrqLocked();        // INTx level (deasserted in MSI-X mode)
}

void NvmeController::ProcessSq(Queue& sq) {
    if (!sq.exists || sq.size == 0) return;
    while (sq.head != sq.tail) {
        uint8_t raw[64];
        bool fetched = mem_.Read(sq.addr + static_cast<uint64_t>(sq.head) * 64,
                                 raw, sizeof(raw));
        sq.head = static_cast<uint16_t>((sq.head + 1) % sq.size);
        uint32_t sqe[16]{};
        if (fetched) {
            for (int i = 0; i < 16; ++i) {
                sqe[i] = static_cast<uint32_t>(raw[i * 4]) |
                         (static_cast<uint32_t>(raw[i * 4 + 1]) << 8) |
                         (static_cast<uint32_t>(raw[i * 4 + 2]) << 16) |
                         (static_cast<uint32_t>(raw[i * 4 + 3]) << 24);
            }
        }
        uint16_t cid = static_cast<uint16_t>(sqe[0] >> 16);
        uint32_t dw0 = 0;
        uint16_t status = fetched ? (sq.qid == 0 ? ExecAdmin(sqe, dw0)
                                                 : ExecIo(sqe, dw0))
                                  : kDataXferError;
        Queue& cq = (sq.qid == 0) ? admin_cq_ : io_cq_[sq.cqid];
        PostCqe(cq, dw0, sq.head, sq.qid, cid, status);
        ++cmds_done_;
    }
}

// ---- PRP DMA -------------------------------------------------------------
bool NvmeController::PrpWalk(
    uint64_t prp1, uint64_t prp2, size_t len,
    const std::function<bool(uint64_t gpa, size_t chunk, size_t done)>& fn) {
    if (len == 0) return true;
    const uint32_t page = PageSize();

    // First chunk runs to the end of PRP1's page (PRP1 may be unaligned).
    size_t first = std::min(len, static_cast<size_t>(page - (prp1 & (page - 1))));
    if (!fn(prp1, first, 0)) return false;
    size_t done = first;
    if (done == len) return true;

    size_t remaining = len - done;
    if (remaining <= page) {
        // PRP2 is the second (and last) data page.
        return fn(prp2, remaining, done);
    }

    // PRP2 points to a PRP list: an array of 64-bit page addresses for
    // the remaining pages. When the list fills a page and more entries
    // are needed, the last entry of the list page chains to the next
    // list page instead of naming a data page.
    const size_t entries_per_page = page / 8;
    size_t pages_left = (remaining + page - 1) / page;
    uint64_t list = prp2;
    auto read_entry = [&](uint64_t list_addr, size_t idx, uint64_t& out) {
        uint8_t b[8];
        if (!mem_.Read(list_addr + idx * 8, b, sizeof(b))) return false;
        out = 0;
        for (int i = 0; i < 8; ++i) out |= static_cast<uint64_t>(b[i]) << (8 * i);
        return true;
    };
    while (pages_left > 0) {
        bool chain = pages_left > entries_per_page;
        size_t in_this = chain ? entries_per_page - 1 : pages_left;
        for (size_t i = 0; i < in_this; ++i) {
            uint64_t entry = 0;
            if (!read_entry(list, i, entry)) return false;
            size_t chunk = std::min<size_t>(page, remaining);
            if (!fn(entry, chunk, done)) return false;
            done += chunk;
            remaining -= chunk;
            --pages_left;
        }
        if (chain) {
            uint64_t next = 0;
            if (!read_entry(list, entries_per_page - 1, next)) return false;
            list = next;
        }
    }
    return true;
}

bool NvmeController::DmaReadPrp(uint64_t prp1, uint64_t prp2, uint8_t* dst, size_t len) {
    return PrpWalk(prp1, prp2, len,
                   [&](uint64_t gpa, size_t chunk, size_t done) {
                       return mem_.Read(gpa, dst + done, chunk);
                   });
}

bool NvmeController::DmaWritePrp(uint64_t prp1, uint64_t prp2, const uint8_t* src, size_t len) {
    return PrpWalk(prp1, prp2, len,
                   [&](uint64_t gpa, size_t chunk, size_t done) {
                       return mem_.Write(gpa, src + done, chunk);
                   });
}

// ---- Admin commands --------------------------------------------------------
uint16_t NvmeController::ExecAdmin(const uint32_t sqe[16], uint32_t& dw0) {
    const uint8_t opcode = static_cast<uint8_t>(sqe[0] & 0xFF);
    const uint32_t nsid = sqe[1];
    const uint64_t prp1 = Sqe64(sqe, 6);
    const uint64_t prp2 = Sqe64(sqe, 8);
    dw0 = 0;

    // SGL data transfers (PSDT != 0) are not advertised (SGLS = 0).
    if (((sqe[0] >> 14) & 0x3) != 0) return kInvalidField;

    switch (opcode) {
    case 0x00: { // Delete I/O Submission Queue
        uint16_t qid = static_cast<uint16_t>(sqe[10] & 0xFFFF);
        if (qid < 1 || qid > kMaxIoQueues || !io_sq_[qid].exists)
            return kInvalidQueueId;
        io_sq_[qid] = Queue{};
        return kOk;
    }
    case 0x04: { // Delete I/O Completion Queue
        uint16_t qid = static_cast<uint16_t>(sqe[10] & 0xFFFF);
        if (qid < 1 || qid > kMaxIoQueues || !io_cq_[qid].exists)
            return kInvalidQueueId;
        for (int i = 1; i <= kMaxIoQueues; ++i) {
            if (io_sq_[i].exists && io_sq_[i].cqid == qid)
                return kInvalidQueueDel; // SQs still attached
        }
        io_cq_[qid] = Queue{};
        UpdateIrqLocked();
        return kOk;
    }
    case 0x05: { // Create I/O Completion Queue
        uint16_t qid = static_cast<uint16_t>(sqe[10] & 0xFFFF);
        uint32_t entries = ((sqe[10] >> 16) & 0xFFFF) + 1; // QSIZE is 0-based
        bool pc = (sqe[11] & 0x1) != 0;
        bool ien = (sqe[11] & 0x2) != 0;
        uint16_t iv = static_cast<uint16_t>((sqe[11] >> 16) & 0xFFFF);
        if (qid < 1 || qid > kMaxIoQueues || io_cq_[qid].exists)
            return kInvalidQueueId;
        if (entries < 2 || entries > kMaxQueueEntries)
            return kInvalidQueueSize;
        if (!pc) return kInvalidField; // non-contiguous queues unsupported
        Queue& cq = io_cq_[qid];
        cq = Queue{};
        cq.exists = true;
        cq.is_cq = true;
        cq.qid = qid;
        cq.size = static_cast<uint16_t>(entries);
        cq.addr = prp1;
        cq.phase = 1;
        cq.irq_enabled = ien;
        cq.irq_vector = iv;
        return kOk;
    }
    case 0x01: { // Create I/O Submission Queue
        uint16_t qid = static_cast<uint16_t>(sqe[10] & 0xFFFF);
        uint32_t entries = ((sqe[10] >> 16) & 0xFFFF) + 1; // QSIZE is 0-based
        bool pc = (sqe[11] & 0x1) != 0;
        uint16_t cqid = static_cast<uint16_t>((sqe[11] >> 16) & 0xFFFF);
        if (qid < 1 || qid > kMaxIoQueues || io_sq_[qid].exists)
            return kInvalidQueueId;
        if (entries < 2 || entries > kMaxQueueEntries)
            return kInvalidQueueSize;
        if (cqid < 1 || cqid > kMaxIoQueues || !io_cq_[cqid].exists)
            return kCqInvalid;
        if (!pc) return kInvalidField;
        Queue& sq = io_sq_[qid];
        sq = Queue{};
        sq.exists = true;
        sq.is_cq = false;
        sq.qid = qid;
        sq.size = static_cast<uint16_t>(entries);
        sq.addr = prp1;
        sq.cqid = cqid;
        return kOk;
    }
    case 0x02: { // Get Log Page
        uint8_t lid = static_cast<uint8_t>(sqe[10] & 0xFF);
        uint32_t numdl = (sqe[10] >> 16) & 0xFFFF;
        uint32_t numdu = sqe[11] & 0xFFFF;
        uint64_t bytes = ((static_cast<uint64_t>(numdu) << 16) | numdl) + 1;
        bytes *= 4; // NUMD counts dwords, 0-based
        uint64_t offset = Sqe64(sqe, 12); // log page offset (LPO)
        if (lid != 1 && lid != 2 && lid != 3) return kInvalidLogPage;
        if (bytes > (1u << 20)) return kInvalidField; // sanity cap
        std::vector<uint8_t> buf(static_cast<size_t>(bytes), 0);
        if (lid == 2) {
            // SMART / Health Information (512 bytes): no critical
            // warning, 300 K composite temperature, 100% spare.
            uint8_t smart[512]{};
            Put16(smart + 1, 300);
            smart[3] = 100; // available spare
            if (offset < sizeof(smart)) {
                size_t n = std::min(buf.size(),
                                    sizeof(smart) - static_cast<size_t>(offset));
                std::memcpy(buf.data(), smart + offset, n);
            }
        }
        // LID 1 (error information) and LID 3 (firmware slots) read as
        // zeros: no errors recorded, single firmware slot.
        if (!DmaWritePrp(prp1, prp2, buf.data(), buf.size()))
            return kDataXferError;
        return kOk;
    }
    case 0x06: { // Identify
        uint8_t cns = static_cast<uint8_t>(sqe[10] & 0xFF);
        std::vector<uint8_t> buf(4096, 0);
        switch (cns) {
        case 0x00: // Identify Namespace
            if (nsid != 1) return kInvalidNamespace;
            BuildIdentifyNamespace(buf.data());
            break;
        case 0x01: // Identify Controller
            BuildIdentifyController(buf.data());
            break;
        case 0x02: // Active Namespace ID list (NSID = starting ID)
            if (nsid == 0) Put32(buf.data(), 1);
            break;
        case 0x03: // Namespace Identification Descriptor list: zeros
            if (nsid != 1) return kInvalidNamespace;
            break;
        default:
            return kInvalidField;
        }
        if (!DmaWritePrp(prp1, prp2, buf.data(), buf.size()))
            return kDataXferError;
        return kOk;
    }
    case 0x08: // Abort: synchronous execution => nothing ever in flight.
        return kOk;
    case 0x09: { // Set Features
        uint8_t fid = static_cast<uint8_t>(sqe[10] & 0xFF);
        if (fid == 0) return kInvalidField;
        if (fid == 0x07) { // Number of Queues (0-based counts)
            uint32_t nsqr = std::min(sqe[11] & 0xFFFF,
                                     static_cast<uint32_t>(kMaxIoQueues - 1));
            uint32_t ncqr = std::min((sqe[11] >> 16) & 0xFFFF,
                                     static_cast<uint32_t>(kMaxIoQueues - 1));
            dw0 = (ncqr << 16) | nsqr;
            features_[fid] = dw0;
        } else {
            features_[fid] = sqe[11];
        }
        feature_set_[fid] = true;
        return kOk;
    }
    case 0x0A: { // Get Features
        uint8_t fid = static_cast<uint8_t>(sqe[10] & 0xFF);
        if (fid == 0) return kInvalidField;
        if (feature_set_[fid]) {
            dw0 = features_[fid];
        } else {
            switch (fid) {
            case 0x06: dw0 = 1;          // Volatile Write Cache: enabled
            break;
            case 0x07: dw0 = 0x00030003; // Number of Queues: 4 + 4
            break;
            default:   dw0 = 0; // incl. FID 2 (power state 0)
            break;
            }
        }
        return kOk;
    }
    case 0x0C:
        // Async Event Request: a real controller holds this pending
        // until an event occurs. This model has no async events, so it
        // completes immediately with DW0 = 0 (documented deviation;
        // guests that re-post AERs on completion will see a benign
        // zeroed event rather than a hung admin queue).
        return kOk;
    case 0x18: // Keep Alive
        return kOk;
    case 0x80: // Format NVM: not advertised (OACS bit 1 = 0).
        return kInvalidOpcode;
    default:
        return kInvalidOpcode;
    }
}

// ---- I/O commands ------------------------------------------------------------
uint16_t NvmeController::ExecIo(const uint32_t sqe[16], uint32_t& dw0) {
    const uint8_t opcode = static_cast<uint8_t>(sqe[0] & 0xFF);
    const uint32_t nsid = sqe[1];
    const uint64_t prp1 = Sqe64(sqe, 6);
    const uint64_t prp2 = Sqe64(sqe, 8);
    dw0 = 0;

    if (((sqe[0] >> 14) & 0x3) != 0) return kInvalidField; // no SGL
    if (!disk_) return kInvalidNamespace;
    // Flush also accepts the broadcast NSID; everything else is NS 1.
    if (nsid != 1 && !(opcode == 0x00 && nsid == 0xFFFFFFFFu))
        return kInvalidNamespace;

    if (opcode == 0x00) { // Flush
        return disk_->Flush() ? kOk : kInternalError;
    }

    if (opcode == 0x09) { // Dataset Management
        uint32_t nr = (sqe[10] & 0xFF) + 1; // NR is 0-based
        bool deallocate = (sqe[11] & 0x4) != 0;
        if (!deallocate) return kOk; // other attributes are hints only
        std::vector<uint8_t> ranges(static_cast<size_t>(nr) * 16);
        if (!DmaReadPrp(prp1, prp2, ranges.data(), ranges.size()))
            return kDataXferError;
        const uint64_t sectors = disk_->SizeBytes() / kSectorSize;
        for (uint32_t i = 0; i < nr; ++i) {
            const uint8_t* r = ranges.data() + i * 16;
            auto rd32 = [&](int off) {
                return static_cast<uint32_t>(r[off]) |
                       (static_cast<uint32_t>(r[off + 1]) << 8) |
                       (static_cast<uint32_t>(r[off + 2]) << 16) |
                       (static_cast<uint32_t>(r[off + 3]) << 24);
            };
            uint64_t nlb = static_cast<uint64_t>(rd32(4)) + 1; // 0-based
            uint64_t slba = static_cast<uint64_t>(rd32(8)) |
                            (static_cast<uint64_t>(rd32(12)) << 32);
            if (slba >= sectors) continue; // trim past end: nothing to do
            nlb = std::min(nlb, sectors - slba);
            if (!disk_->Discard(slba * kSectorSize, nlb * kSectorSize))
                return kInternalError;
        }
        return kOk;
    }

    // Data commands share SLBA (DW10..11) and NLB (DW12 bits 0..15,
    // 0-based). Write Uncorrectable (0x04) is deliberately not
    // implemented (ONCS bit 1 = 0) and falls to invalid opcode below.
    if (opcode != 0x01 && opcode != 0x02 && opcode != 0x05 && opcode != 0x08)
        return kInvalidOpcode;

    const uint64_t slba = Sqe64(sqe, 10);
    const uint64_t nlb = (sqe[12] & 0xFFFF) + 1;
    const uint64_t sectors = disk_->SizeBytes() / kSectorSize;
    if (slba > sectors || nlb > sectors - slba) return kLbaOutOfRange;
    const size_t bytes = static_cast<size_t>(nlb * kSectorSize);
    const uint64_t byte_off = slba * kSectorSize;
    std::vector<uint8_t> buf(bytes);

    switch (opcode) {
    case 0x02: // Read
        if (!disk_->Read(byte_off, buf.data(), bytes)) return kInternalError;
        if (!DmaWritePrp(prp1, prp2, buf.data(), bytes)) return kDataXferError;
        return kOk;
    case 0x01: // Write
        if (!DmaReadPrp(prp1, prp2, buf.data(), bytes)) return kDataXferError;
        if (!disk_->Write(byte_off, buf.data(), bytes)) return kInternalError;
        if (sqe[12] & (1u << 30)) disk_->Flush(); // FUA
        return kOk;
    case 0x05: { // Compare
        std::vector<uint8_t> guest(bytes);
        if (!DmaReadPrp(prp1, prp2, guest.data(), bytes)) return kDataXferError;
        if (!disk_->Read(byte_off, buf.data(), bytes)) return kInternalError;
        return std::memcmp(guest.data(), buf.data(), bytes) == 0
                   ? kOk
                   : kCompareFailure;
    }
    case 0x08: // Write Zeroes (buf is already zero-filled)
        if (!disk_->Write(byte_off, buf.data(), bytes)) return kInternalError;
        if (sqe[12] & (1u << 30)) disk_->Flush(); // FUA
        return kOk;
    default:
        return kInvalidOpcode; // unreachable, kept for clarity
    }
}

// ---- Identify data -----------------------------------------------------------
void NvmeController::BuildIdentifyController(uint8_t out[4096]) {
    std::memset(out, 0, 4096);
    const uint64_t disk_bytes = disk_ ? disk_->SizeBytes() : 0;
    Put16(out + 0, 0x1B36);   // VID
    Put16(out + 2, 0x1B36);   // SSVID
    PutString(out + 4, 20, "NWNVME00000000000001");      // SN
    PutString(out + 24, 40, "NoWare NVMe Virtual Disk"); // MN
    PutString(out + 64, 8, "1.0");                       // FR
    out[72] = 0;              // RAB
    // IEEE OUI @73..75 left zero.
    out[76] = 0;              // CMIC: single controller/port
    out[77] = 0;              // MDTS: no transfer-size limit
    Put16(out + 78, 1);       // CNTLID
    Put32(out + 80, 0x00010400); // VER 1.4.0
    // RTD3R/RTD3E/OAES/CTRATT/RRLS @84..103 zero.
    out[111] = 1;             // CNTRLTYPE: I/O controller
    // FGUID @112..127 zero.
    Put16(out + 256, 0);      // OACS: no format / namespace management
    out[258] = 3;             // ACL
    out[259] = 3;             // AERL
    out[260] = 0;             // FRMW: one slot, no reset-free activation
    out[261] = 1;             // LPA: SMART log supported
    out[262] = 0;             // ELPE
    out[263] = 0;             // NPSS: one power state
    out[264] = 0;             // AVSCC
    out[265] = 0;             // APSTA
    Put16(out + 266, 350);    // WCTEMP (K)
    Put16(out + 268, 370);    // CCTEMP (K)
    Put16(out + 270, 0);      // MTFA
    // HMPRE/HMMIN @272..279 zero.
    Put128(out + 280, disk_bytes); // TNVMCAP
    Put128(out + 296, 0);          // UNVMCAP
    // RPMBS/EDSTT/DSTO/FWUG @312..319 zero.
    Put16(out + 320, 0);      // KAS: keep-alive timer not required
    // HCTMA/MNTMT/MXTMT/SANICAP/HMMINDS/HMMAXD/NSETIDMAX/ENDGIDMAX/
    // ANATT/ANACAP/ANAGRPMAX/NANAGRPID/PELS/DOMAINID ... zero.
    out[512] = 0x66;          // SQES: required = max = 64 bytes (2^6)
    out[513] = 0x44;          // CQES: required = max = 16 bytes (2^4)
    Put16(out + 514, 0);      // MAXCMD
    Put32(out + 516, 1);      // NN: one namespace
    // ONCS: Compare (bit 0) | Dataset Management (bit 2) |
    // Write Zeroes (bit 3). Write Uncorrectable / Verify not offered.
    Put16(out + 520, 0x000D);
    Put16(out + 522, 0);      // FUSES
    out[523] = 0;             // FNA
    out[524] = 1;             // VWC: volatile write cache present
    Put16(out + 525, 0);      // AWUN
    Put16(out + 527, 0);      // AWUPF
    out[529] = 0;             // NVSCC
    out[530] = 0;             // NWPC
    Put16(out + 531, 0);      // ACWU
    Put32(out + 536, 0);      // SGLS: PRP only
    // MNAN/MAXDNA/MAXCNA/OAQD/RHIRI/HCTM/MNMT/MXMT/... zero.
    // Power State Descriptor 0 @2048: all zero (MP = 0).
}

void NvmeController::BuildIdentifyNamespace(uint8_t out[4096]) {
    std::memset(out, 0, 4096);
    const uint64_t disk_bytes = disk_ ? disk_->SizeBytes() : 0;
    const uint64_t sectors = disk_bytes / kSectorSize;
    Put64(out + 0, sectors);   // NSZE
    Put64(out + 8, sectors);   // NCAP
    Put64(out + 16, sectors);  // NUSE
    out[24] = 0;               // NSFEAT
    out[25] = 0;               // NLBAF: one LBA format
    out[26] = 0;               // FLBAS: format 0, no metadata
    out[27] = 0;               // MC
    out[28] = 0;               // DPC
    out[29] = 0;               // DPS: no protection information
    out[30] = 0;               // NMIC
    out[31] = 0;               // RESCAP
    out[32] = 0;               // FPI
    out[33] = 0;               // DLFEAT
    // NAWUN/NAWUPF/NACWU/NABSN/NABO/NABSPF/NOIOB @34..47 zero.
    Put128(out + 48, disk_bytes); // NVMCAP
    // NPWG/NPWA/NPDG/NPDA/NOWS/MSSRL/MCL/MSRC @64..95 zero.
    // NGUID @104: deterministic, stable across boots.
    std::memcpy(out + 104, "NoWareNVMeNS0001", 16);
    // EUI64 @120: 00-1B-36 OUI-style prefix + namespace 1.
    const uint8_t eui64[8] = {0x00, 0x1B, 0x36, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::memcpy(out + 120, eui64, sizeof(eui64));
    Put32(out + 128, 9u << 16); // LBAF0: LBADS = 9 (512-byte LBAs), MS = 0
}

// ---- MMIO register file --------------------------------------------------------
uint64_t NvmeController::Read(uint64_t offset, uint32_t size) {
    if (size != 1 && size != 2 && size != 4 && size != 8) return ~0ULL;
    std::lock_guard<std::mutex> lk(mtx_);
    uint64_t msix_val = 0;
    if (msix_.MmioRead(offset, size, msix_val)) return msix_val;

    auto read32 = [&](uint64_t off) -> uint32_t {
        // CAP: MQES=1023, CQR, TO=10 (5 s), DSTRD=0, CSS bit 37 (NVM
        // command set), MPSMIN=MPSMAX=0 (4 KiB pages).
        constexpr uint64_t kCap = 1023ull | (1ull << 16) | (10ull << 24) |
                                  (1ull << 37);
        switch (off) {
        case 0x00: return static_cast<uint32_t>(kCap);
        case 0x04: return static_cast<uint32_t>(kCap >> 32);
        case 0x08: return 0x00010400; // VS 1.4.0
        case 0x0C: return int_mask_;  // INTMS
        case 0x10: return 0;          // INTMC (write-only)
        case 0x14: return cc_;        // CC
        case 0x1C: {                  // CSTS
            uint32_t csts = ready_ ? 1u : 0u; // RDY
            if (((cc_ >> 14) & 0x3) != 0 && (cc_ & 0x1) == 0)
                csts |= 2u << 2; // SHST = shutdown complete
            return csts;
        }
        case 0x24: return aqa_;
        case 0x28: return static_cast<uint32_t>(asq_);
        case 0x2C: return static_cast<uint32_t>(asq_ >> 32);
        case 0x30: return static_cast<uint32_t>(acq_);
        case 0x34: return static_cast<uint32_t>(acq_ >> 32);
        default:   return 0; // doorbells are write-only; rest unimplemented
        }
    };

    uint64_t value = 0;
    for (uint32_t i = 0; i < size; ++i) {
        uint64_t at = offset + i;
        uint32_t dword = read32(at & ~3ull);
        uint8_t byte = static_cast<uint8_t>(dword >> ((at & 3) * 8));
        value |= static_cast<uint64_t>(byte) << (8 * i);
    }
    return value;
}

void NvmeController::Write(uint64_t offset, uint32_t size, uint64_t value) {
    if (size != 1 && size != 2 && size != 4 && size != 8) return;
    std::lock_guard<std::mutex> lk(mtx_);
    if (msix_.MmioWrite(offset, size, value)) return;

    std::function<void(uint64_t, uint32_t)> write32 =
        [&](uint64_t off, uint32_t v) {
            switch (off) {
            case 0x0C: // INTMS: write sets mask bits
                int_mask_ |= v;
                UpdateIrqLocked();
                break;
            case 0x10: { // INTMC: write clears mask bits
                int_mask_ &= ~v;
                // CQs with unconsumed completions whose vector was just
                // unmasked raise MSI-X now (INTx re-evaluates below).
                auto check = [this](const Queue& cq) {
                    if (!cq.exists || cq.size == 0) return;
                    uint16_t pending = static_cast<uint16_t>(
                        (cq.tail + cq.size - cq.head) % cq.size);
                    if (pending != 0) RaiseMsixForCqLocked(cq);
                };
                check(admin_cq_);
                for (int i = 1; i <= kMaxIoQueues; ++i) check(io_cq_[i]);
                UpdateIrqLocked();
                break;
            }
            case 0x14: { // CC
                bool was_en = (cc_ & 0x1) != 0;
                bool now_en = (v & 0x1) != 0;
                cc_ = v;
                if (!was_en && now_en) SetEnabled(true);
                else if (was_en && !now_en) SetEnabled(false);
                break;
            }
            case 0x24: // AQA (ASQS/ACQS are 12 bits each)
                aqa_ = v & 0x0FFF0FFFu;
                break;
            case 0x28: // ASQ low (bits 0..11 reserved)
                asq_ = (asq_ & ~0xFFFFFFFFull) | (v & ~0xFFFu);
                break;
            case 0x2C: // ASQ high
                asq_ = (asq_ & 0xFFFFFFFFull) |
                       (static_cast<uint64_t>(v) << 32);
                break;
            case 0x30: // ACQ low
                acq_ = (acq_ & ~0xFFFFFFFFull) | (v & ~0xFFFu);
                break;
            case 0x34: // ACQ high
                acq_ = (acq_ & 0xFFFFFFFFull) |
                       (static_cast<uint64_t>(v) << 32);
                break;
            default:
                if (off >= 0x1000 && off < 0x1000 + 2 * (kMaxIoQueues + 1) * 4 &&
                    (off & 0x3) == 0) {
                    // Doorbells (DSTRD = 0): SQn tail at 0x1000+2n*4,
                    // CQn head at 0x1000+(2n+1)*4; n=0 is admin.
                    uint32_t idx = static_cast<uint32_t>((off - 0x1000) / 4);
                    int n = static_cast<int>(idx / 2);
                    if ((idx & 1) == 0) {
                        Queue& sq = (n == 0) ? admin_sq_ : io_sq_[n];
                        if (sq.exists && sq.size != 0) {
                            sq.tail = static_cast<uint16_t>(v % sq.size);
                            ProcessSq(sq); // synchronous execution
                        }
                    } else {
                        Queue& cq = (n == 0) ? admin_cq_ : io_cq_[n];
                        if (cq.exists && cq.size != 0) {
                            cq.head = static_cast<uint16_t>(v % cq.size);
                            UpdateIrqLocked();
                        }
                    }
                }
                // CAP/VS/CSTS and everything else: writes ignored.
                break;
            }
        };

    if (size == 4 && (offset & 0x3) == 0) {
        write32(offset, static_cast<uint32_t>(value));
    } else if (size == 8 && (offset & 0x3) == 0) {
        write32(offset, static_cast<uint32_t>(value));
        write32(offset + 4, static_cast<uint32_t>(value >> 32));
    } else {
        // Sub-dword / unaligned write: merge into each affected dword,
        // using the same values Read() exposes (INTMC and doorbells
        // read 0, so merges there are exact). Done inline rather than
        // via Read() to avoid re-locking mtx_.
        for (uint64_t at = offset & ~3ull; at < offset + size; at += 4) {
            uint32_t merged = 0;
            // Current dword value for mergeable registers.
            switch (at) {
            case 0x0C: merged = int_mask_; break;
            case 0x14: merged = cc_; break;
            case 0x24: merged = aqa_; break;
            case 0x28: merged = static_cast<uint32_t>(asq_); break;
            case 0x2C: merged = static_cast<uint32_t>(asq_ >> 32); break;
            case 0x30: merged = static_cast<uint32_t>(acq_); break;
            case 0x34: merged = static_cast<uint32_t>(acq_ >> 32); break;
            default:   merged = 0; break; // INTMC / doorbells read as 0
            }
            for (uint32_t i = 0; i < size; ++i) {
                uint64_t byte_at = offset + i;
                if ((byte_at & ~3ull) != at) continue;
                uint32_t shift = static_cast<uint32_t>((byte_at & 3) * 8);
                merged &= ~(0xFFu << shift);
                merged |= static_cast<uint32_t>((value >> (8 * i)) & 0xFF) << shift;
            }
            write32(at, merged);
        }
    }
}

} // namespace noware::vmm
