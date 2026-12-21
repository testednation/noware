# NoWare PC-class devices: AHCI, NVMe, e1000

Real controller models so a VM — and especially a Live Hardware Boot
Test — presents the same hardware classes as a bare-metal PC. A Windows
install that only carries an AHCI/NVMe boot driver now fails (or boots)
here exactly as it would on real hardware, instead of being masked by
IDE/virtio fallbacks.

> Status: shipped in **v2.6.0** (merged from the device slice built on
> v2.4.1, conflicts with v2.5.0 P1 resolved; multi-disk targets land on
> the same controller class). Register/unit-tested
> (`tests/test_devices.cpp`); not yet boot-tested with a real
> Windows/Linux guest, and not real-hardware proof. v2.8.0 adds MSI-X
> on all three controllers (INTx fallback retained), a 64-bit NVMe
> BAR0/BAR1 pair, and the synthetic guest-boot proof harness
> (`noware-cli boot-proof`; synthetic guest only).

## How to select them

- Disk attachment bus: `"ahci"` (alias `"sata"`), `"nvme"`, `"ide"`,
  `"virtio-blk"`, `"virtio-scsi"` (`DiskAttachment.bus`).
- NIC: `VmConfig.net_device = "e1000" | "virtio-net" | "none"`, optional
  `VmConfig.mac_address = "52:54:00:12:34:56"`.
- Live-hardware profiles already ask for these classes: `strict` /
  `uefi` / `winpe` / `linux` → AHCI + e1000; `mirror` / `win11` → NVMe +
  e1000; `bios` → IDE + e1000. The AHCI/NVMe/e1000 profile-vs-actual
  gaps are gone from reports; Secure Boot enforcement and legacy BIOS
  remain reported gaps.
- ISO media attaches as ATAPI on AHCI when an AHCI disk is present,
  otherwise on IDE secondary as before.

## AHCI — Intel ICH9 (8086:2922, class 010601, ABAR BAR5)

6 ports, ATA + ATAPI per port.

Implemented: HBA CAP/GHC/IS/PI/VS/CAP2/BOHC; per-port
CLB/CLBU/FB/FBU/IS/IE/CMD/TFD/SIG/SSTS/SCTL/SERR/SACT/CI; command list +
command table + PRDT scatter-gather DMA; H2D/D2H/PIO-Setup/DMA-Setup/SDB
FIS in the received-FIS area; IDENTIFY DEVICE / IDENTIFY PACKET;
READ/WRITE DMA EXT (LBA48) and DMA (LBA28); READ/WRITE SECTORS (EXT)
PIO via PRDT; READ/WRITE FPDMA QUEUED (NCQ, SACT tags, SDB completion);
FLUSH CACHE (EXT); SET FEATURES; CHECK POWER; DEVICE RESET; NOP;
ATAPI PACKET (INQUIRY, READ CAPACITY, READ(10/12), READ TOC,
GET CONFIGURATION/EVENT, MODE SENSE, REQUEST SENSE, TEST UNIT READY,
START/STOP, PREVENT/ALLOW); COMRESET; CLO; level INTx IRQ gated by
PxIE + GHC.IE.

MSI-X: PCI capability, 7 vectors, table/PBA in ABAR space (0x800/0x900), per-port vectors 1-6 (0 = global, never raised),
mask/pending semantics; INTx fallback when MSI-X is disabled.
Not implemented: port multipliers, staggered spin-up/partial/slumber
power states (SSTS IPM always active), CCC/EMS, BIST, mechanical
presence switch, ATAPI DMA packet mode nuances, TRIM (DATA SET
MANAGEMENT 0x06 is not handled; use NVMe DSM for discard testing).

Driver expectations: Windows inbox `storahci.sys`, Linux `ahci`,
OVMF `AhciDxe`. 512-byte logical sectors.

## NVMe — 1B36:0010, class 010802, BAR0 MMIO

Admin queue + up to 4 I/O queue pairs, 1 namespace, PRP DMA, MSI-X
(5 vectors, table/PBA at BAR0 0x2000/0x2100, per-queue) with INTx
fallback, 64-bit BAR0/BAR1 MMIO pair
(doorbells decode above 4 GB).

Implemented: CAP/VS/INTMS/INTMC/CC/CSTS/AQA/ASQ/ACQ + doorbells
(DSTRD 0); enable/disable + RDY; admin Create/Delete I/O CQ/SQ,
Identify (controller / namespace / active-NS list), Get/Set Features
(number of queues, volatile write cache, arbitration, power, temp,
error recovery, interrupt coalescing/vector, write atomicity, async
event config, APST, timestamp — stored and read back), Get Log Page
(error / SMART-health / firmware slots, zero-filled + plausible SMART
fields), Abort, Keep Alive, Async Event Request (completes immediately);
I/O Read/Write/Flush/Compare/Write Zeroes/Dataset Management
(deallocate → block Discard); PRP1/PRP2/PRP-list (incl. chained lists)
at CC.MPS page size; phase-bit CQEs; LBA-out-of-range (SC 0x80) and
invalid opcode/field/namespace statuses; Identify fields incl.
MN/SN/FR, NN=1, SQES/CQES, ONCS (compare+DSM+write-zeroes), NSZE/NCAP/
NUSE, LBAF 512B, NGUID/EUI64.

Not implemented: multiple namespaces, SGL
(PRP only, SGLS=0), reservations, fused operations, Format NVM /
Namespace Management (invalid-opcode status), Write Uncorrectable,
Verify, persistent event log, CMB/PMR, host memory buffer, shutdown
notification timing (SHST reports complete immediately).

Driver expectations: Windows inbox `stornvme.sys`, Linux `nvme`,
OVMF `NvmExpressDxe`. Namespace size follows the attached image;
live-test CoW wrapping applies unchanged (base never written).

## e1000 — Intel 82540EM (8086:100E, class 020000)

BAR0 MMIO (128 KB) + BAR2 I/O declared; legacy descriptor rings.

Implemented: CTRL/STATUS (link always up, 1000 Mb/s full duplex),
CTRL_EXT, EECD/EERD (EEPROM with MAC + 0xBABA checksum), MDIC PHY
(BMCR/BMSR/ID/ANAR/ANLPAR/1000BASE-T status), ICR/ICS/IMS/IMC with
read-to-clear and level IRQ, RCTL/TCTL/TIPG, RDBAL/H+RDLEN+RDH/RDT,
TDBAL/H+TDLEN+TDH/TDT, RXCSUM/RFCTL/MTA/RAL/RAH (16 filters) storage,
legacy RX descriptors (multi-descriptor frames, BSIZE/BSEX buffer
sizes, DD/EOP writeback, RXO on full ring, unicast/broadcast filtering
via RAL/RAH + BAM/UPE/MPE), legacy TX descriptors (multi-descriptor
frames until EOP, DD writeback on RS, TXDW/TXQE causes). TX frames go
to the SLIRP NAT backend (same `ProcessGuestEthernetFrame` path as
virtio-net: ARP/DHCP/ICMP/DNS); replies are delivered through the RX
ring. With no backend, frames are dropped and counted
(`TxDroppedNoBackend`), never faked.

MSI-X: PCI capability, 3 vectors, table/PBA in BAR0 space (0x10000/0x10100), cause vectors,
mask/pending semantics; INTx fallback when disabled.
Not implemented: VLAN tag insertion/stripping (VLE ignored),
checksum offload computation (RXCSUM stored, checksums not filled),
TSO/large-send, jumbo beyond descriptor chaining, MTA hash filtering
(multicast needs MPE), pause frames/flow control, Wake-on-LAN,
I/O-BAR indirect register access (MMIO semantics only; inbox drivers
use MMIO), PHY auto-negotiation state machine (link is always up).

Driver expectations: Windows inbox `e1g60x64.sys` (Intel PRO/1000),
Linux `e1000`, OVMF `VirtioNetDxe` does not apply — use an e1000 UEFI
driver if PXE is needed.

## Honest limits (all three)

- Synchronous completion model: commands finish inside the doorbell/CI
  write; no async DMA timing, no NCQ reordering depth beyond tags.
- MSI-X when the guest enables it; otherwise level INTx on shared GSI
  (AHCI/NVMe 11, e1000 13). AHCI BAR5 and e1000 BAR0/BAR2 remain
  32-bit BARs as on the real parts; NVMe BAR0/BAR1 is a 64-bit pair.
- BAR relocation re-registers the MMIO window (bar callback), unlike
  the older virtio devices.
- Register-tested plus the v2.8.0 synthetic guest-boot proof harness
  (BIOS/UEFI markers, AHCI/NVMe marker reads, e1000 link/loopback).
  A real guest boot (Windows/Linux/OVMF) still needs to be run on a
  Windows host with WHPX or the ring-0 driver — cross-built binaries
  have WHPX disabled.
