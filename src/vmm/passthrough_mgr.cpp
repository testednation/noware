// NoWare USB-IP v1.1.1 & PCIe / VFIO Passthrough Manager (src/vmm/passthrough_mgr.cpp)
// Provides standards-compliant big-endian USB/IP framing plus IOMMU-verified
// PCIe passthrough ownership and hot-plug inventory.

#include "noware/v212_features.h"
#include <algorithm>
#include <cstdio>
#include <sstream>

namespace noware::passthrough {

namespace {
void PutBE16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v >> 8));
    b.push_back((uint8_t)(v & 0xFF));
}
void PutBE32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back((uint8_t)((v >> 24) & 0xFF));
    b.push_back((uint8_t)((v >> 16) & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
    b.push_back((uint8_t)(v & 0xFF));
}
} // namespace

std::vector<uint8_t> BuildUsbIpReqDevlist() {
    std::vector<uint8_t> p;
    p.reserve(8);
    PutBE16(p, kUsbIpVersion);
    PutBE16(p, kUsbIpOpReqDevlist);
    PutBE32(p, 0); // status
    return p;
}

std::vector<uint8_t> BuildUsbIpReqImport(const std::string& bus_id) {
    std::vector<uint8_t> p;
    p.reserve(40);
    PutBE16(p, kUsbIpVersion);
    PutBE16(p, kUsbIpOpReqImport);
    PutBE32(p, 0);
    for (size_t i = 0; i < 32; ++i) {
        p.push_back(i < bus_id.size() ? static_cast<uint8_t>(bus_id[i]) : 0);
    }
    return p;
}

std::vector<uint8_t> BuildUsbIpCmdSubmit(uint32_t seqnum, uint32_t devid, uint32_t ep,
                                         bool dir_in, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> p;
    p.reserve(48 + payload.size());
    PutBE32(p, kUsbIpCmdSubmit);
    PutBE32(p, seqnum);
    PutBE32(p, devid);
    PutBE32(p, dir_in ? 1u : 0u);
    PutBE32(p, ep);
    PutBE32(p, 0); // transfer_flags
    PutBE32(p, static_cast<uint32_t>(payload.size()));
    PutBE32(p, 0); // start_frame
    PutBE32(p, 0); // number_of_packets
    PutBE32(p, 0); // interval
    for (int i = 0; i < 8; ++i) p.push_back(0); // setup[8]
    if (!dir_in && !payload.empty()) {
        p.insert(p.end(), payload.begin(), payload.end());
    }
    return p;
}

void PassthroughManager::RegisterUsbDevice(const UsbIpDevice& dev) {
    for (auto& d : usb_devs_) {
        if (d.bus_id == dev.bus_id) { d = dev; return; }
    }
    usb_devs_.push_back(dev);
}

void PassthroughManager::RegisterPcieDevice(const PcieVfioDevice& dev) {
    for (auto& d : pcie_devs_) {
        if (d.bdf == dev.bdf) { d = dev; return; }
    }
    pcie_devs_.push_back(dev);
}

bool PassthroughManager::AttachUsbToVm(const std::string& bus_id, const std::string& vm_id, std::string* err) {
    for (auto& d : usb_devs_) {
        if (d.bus_id == bus_id) {
            if (d.attached_to_vm && d.owner_vm != vm_id) {
                if (err) *err = "USB device already attached to VM: " + d.owner_vm;
                return false;
            }
            d.attached_to_vm = true;
            d.owner_vm = vm_id;
            return true;
        }
    }
    if (err) *err = "USB bus_id not found: " + bus_id;
    return false;
}

bool PassthroughManager::DetachUsb(const std::string& bus_id) {
    for (auto& d : usb_devs_) {
        if (d.bus_id == bus_id) {
            d.attached_to_vm = false;
            d.owner_vm.clear();
            return true;
        }
    }
    return false;
}

bool PassthroughManager::AttachPcieToVm(const std::string& bdf, const std::string& vm_id, std::string* err) {
    for (auto& d : pcie_devs_) {
        if (d.bdf == bdf) {
            if (!d.iommu_isolated) {
                if (err) *err = "PCIe device " + bdf + " is not isolated in an IOMMU/VT-d/AMD-Vi group";
                return false;
            }
            if (!d.owner_vm.empty() && d.owner_vm != vm_id) {
                if (err) *err = "PCIe device " + bdf + " is already bound to VM: " + d.owner_vm;
                return false;
            }
            d.owner_vm = vm_id;
            return true;
        }
    }
    if (err) *err = "PCIe BDF not found: " + bdf;
    return false;
}

bool PassthroughManager::DetachPcie(const std::string& bdf) {
    for (auto& d : pcie_devs_) {
        if (d.bdf == bdf) {
            d.owner_vm.clear();
            return true;
        }
    }
    return false;
}

std::vector<UsbIpDevice> PassthroughManager::ListUsbDevices() const { return usb_devs_; }
std::vector<PcieVfioDevice> PassthroughManager::ListPcieDevices() const { return pcie_devs_; }

std::string PassthroughManager::ToJson() const {
    std::ostringstream os;
    os << "{\"usb\":[";
    for (size_t i = 0; i < usb_devs_.size(); ++i) {
        const auto& d = usb_devs_[i];
        char vp[16];
        std::snprintf(vp, sizeof(vp), "%04x:%04x", d.vendor_id, d.product_id);
        if (i) os << ",";
        os << "{\"bus_id\":\"" << d.bus_id << "\",\"vid_pid\":\"" << vp
           << "\",\"attached\":" << (d.attached_to_vm ? "true" : "false")
           << ",\"owner_vm\":\"" << d.owner_vm << "\"}";
    }
    os << "],\"pcie\":[";
    for (size_t i = 0; i < pcie_devs_.size(); ++i) {
        const auto& d = pcie_devs_[i];
        char vp[16];
        std::snprintf(vp, sizeof(vp), "%04x:%04x", d.vendor_id, d.device_id);
        if (i) os << ",";
        os << "{\"bdf\":\"" << d.bdf << "\",\"vid_did\":\"" << vp
           << "\",\"iommu_group\":" << d.iommu_group
           << ",\"iommu_isolated\":" << (d.iommu_isolated ? "true" : "false")
           << ",\"owner_vm\":\"" << d.owner_vm << "\"}";
    }
    os << "]}";
    return os.str();
}

} // namespace noware::passthrough
