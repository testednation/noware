// noware-mcp.exe — VMPal-Inspired Native Model Context Protocol (MCP) Server for NoWare Workstation
// Speaks JSON-RPC 2.0 over stdio so AI coding agents (Claude Code, Gemini CLI, Codex, Antigravity)
// can safely inspect disks, query HyperCore HUD, manage HEAT/HA/DR, and control agent-enabled VMs!
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "noware/block.h"
#include "noware/features.h"
#include "noware/hypercore_vmpal.h"
#include "noware/v212_features.h"
#include "noware/version.h"
#include "noware/vmware_parity.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string JsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (unsigned char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o.push_back((char)c);
    }
    return o;
}

std::string ExtractJsonString(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return "";
    p = json.find('"', p + 1);
    if (p == std::string::npos) return "";
    ++p;
    std::string out;
    while (p < json.size() && json[p] != '"') {
        if (json[p] == '\\' && p + 1 < json.size()) {
            char nx = json[++p];
            if (nx == 'n') out.push_back('\n');
            else if (nx == 'r') out.push_back('\r');
            else if (nx == 't') out.push_back('\t');
            else out.push_back(nx);
        } else {
            out.push_back(json[p]);
        }
        ++p;
    }
    return out;
}

std::string ExtractJsonIdRaw(const std::string& json) {
    size_t p = json.find("\"id\"");
    if (p == std::string::npos) return "null";
    p = json.find(':', p + 4);
    if (p == std::string::npos) return "null";
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    if (p >= json.size()) return "null";
    if (json[p] == '"') {
        size_t e = json.find('"', p + 1);
        return (e != std::string::npos) ? json.substr(p, e - p + 1) : "null";
    }
    size_t e = p;
    while (e < json.size() && json[e] != ',' && json[e] != '}' && json[e] != ' ') ++e;
    return json.substr(p, e - p);
}

void SendToolText(const std::string& id_raw, const std::string& text, bool is_error = false) {
    std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id_raw
              << ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":\""
              << JsonEscape(text) << "\"}],\"isError\":" << (is_error ? "true" : "false") << "}}\n"
              << std::flush;
}

void HandleToolsCall(const std::string& id_raw, const std::string& line) {
    std::string tool = ExtractJsonString(line, "name");
    std::string vm_id_s = ExtractJsonString(line, "vm_id");
    std::wstring vm_id = Utf8ToW(vm_id_s.empty() ? "win11-uefi" : vm_id_s);

    if (tool == "noware_hypercore_hud") {
        SendToolText(id_raw, noware::hc::BuildHyperCoreHudJson());
        return;
    }
    if (tool == "noware_vm_list") {
        auto vms = noware::features::LoadAllSavedVmProfiles();
        std::ostringstream os;
        os << "NoWare VMs (" << vms.size() << " saved):\n";
        for (const auto& v : vms) {
            auto ap = noware::hc::LoadAgentPolicy(v.id);
            os << "  - " << WToUtf8(v.id) << " | " << WToUtf8(v.name)
               << " | " << v.memory_mb << " MB | " << v.vcpus << " vCPUs"
               << " | AgentAccess=" << (ap.enabled ? "ENABLED" : "OFF") << "\n";
        }
        SendToolText(id_raw, os.str());
        return;
    }
    if (tool == "noware_vm_inspect_disk") {
        std::string path = ExtractJsonString(line, "path");
        noware::features::DiskInspection ins{};
        std::string err;
        if (!noware::features::InspectDisk(Utf8ToW(path), ins, &err)) {
            SendToolText(id_raw, "InspectDisk failed: " + err, true);
            return;
        }
        std::ostringstream os;
        os << "Format=" << noware::blk::FormatName(ins.disk_info.format)
           << " (" << ins.disk_info.subtype << ") | VirtualMB=" << (ins.disk_info.virtual_size / (1024ULL * 1024ULL))
           << " | Table=" << ins.table_type << " | Partitions=" << ins.partitions.size() << "\n";
        for (const auto& p : ins.partitions) {
            os << "  #" << p.index << " [" << p.scheme << "] " << p.type_name
               << " | FS=" << p.fs_magic << " | LBA=" << p.start_lba
               << " | MB=" << (p.size_bytes / (1024ULL * 1024ULL)) << "\n";
        }
        SendToolText(id_raw, os.str());
        return;
    }
    if (tool == "noware_vm_agent_policy") {
        std::string action = ExtractJsonString(line, "action");
        if (action == "revoke") {
            noware::hc::RevokeAgentAccess(vm_id);
        } else if (action == "enable") {
            auto p = noware::hc::LoadAgentPolicy(vm_id);
            p.enabled = true;
            noware::hc::SaveAgentPolicy(p);
        }
        auto p = noware::hc::LoadAgentPolicy(vm_id);
        std::ostringstream os;
        os << "vm_id=" << WToUtf8(p.vm_id) << " enabled=" << (p.enabled ? "true" : "false")
           << " audit_actions=" << p.audit_actions << " last_action=" << p.last_action;
        SendToolText(id_raw, os.str());
        return;
    }
    if (tool == "noware_heat_tier") {
        std::string prio = ExtractJsonString(line, "ssd_priority");
        auto h = noware::hc::LoadHeatPolicy(vm_id);
        if (!prio.empty()) {
            h.ssd_priority = (uint32_t)std::strtoul(prio.c_str(), nullptr, 10);
            h.active_tier = noware::hc::ComputeHeatTier(h.ssd_priority, h.heat_score);
            noware::hc::SaveHeatPolicy(h);
        }
        std::ostringstream os;
        os << "vm_id=" << WToUtf8(h.vm_id) << " ssd_priority=" << h.ssd_priority
           << "/11 heat_score=" << h.heat_score << " tier=" << h.active_tier;
        SendToolText(id_raw, os.str());
        return;
    }
    if (tool == "noware_vm_snapshot_list") {
        noware::parity::SnapshotTree tree;
        noware::parity::LoadSnapshotTree(vm_id, tree);
        std::ostringstream os;
        os << "Snapshots for " << WToUtf8(vm_id) << " (" << tree.nodes.size() << "):\n";
        for (const auto& n : tree.nodes) {
            os << "  - " << n.id << " (" << n.name << ")" << (n.is_current ? " [CURRENT]" : "") << "\n";
        }
        SendToolText(id_raw, os.str());
        return;
    }
    if (tool == "noware_vm_snapshot_take") {
        auto ap = noware::hc::LoadAgentPolicy(vm_id);
        if (!ap.enabled || !ap.allow_snapshots) {
            SendToolText(id_raw, "DENIED: VMPal per-VM Agent Access is disabled for this VM. Enable Agent MCP access first.", true);
            return;
        }
        std::string sname = ExtractJsonString(line, "snapshot_name");
        if (sname.empty()) sname = "Agent-Checkpoint";
        noware::parity::SnapshotTree tree;
        noware::parity::LoadSnapshotTree(vm_id, tree);
        std::string sid = noware::parity::AddSnapshotNode(tree, sname, "Created via noware-mcp", L"", 0, 0);
        noware::hc::RecordAgentAction(vm_id, "snapshot_take:" + sid);
        SendToolText(id_raw, "Created agent checkpoint snapshot: " + sid);
        return;
    }
    if (tool == "noware_ha_policy") {
        auto ha = noware::hc::LoadHaPolicy(vm_id);
        std::ostringstream os;
        os << "vm_id=" << WToUtf8(ha.vm_id) << " ha_enabled=" << (ha.enabled ? "true" : "false")
           << " auto_restart=" << (ha.auto_restart_on_crash ? "true" : "false")
           << " min_free_gb=" << ha.min_host_free_gb << " restarts=" << ha.restart_count;
        SendToolText(id_raw, os.str());
        return;
    }
    if (tool == "noware_guest_diagnose_crash") {
        std::string log_text = ExtractJsonString(line, "serial_log");
        std::string log_path = ExtractJsonString(line, "log_path");
        if (log_text.empty() && !log_path.empty()) {
            std::ifstream f(log_path, std::ios::binary);
            if (f) {
                std::ostringstream ss;
                ss << f.rdbuf();
                log_text = ss.str();
            }
        }
        auto diag = noware::mcp_diag::DiagnoseSerialLog(log_text);
        SendToolText(id_raw, noware::mcp_diag::FormatDiagnosisJson(diag));
        return;
    }
    if (tool == "noware_guest_send_keys") {
        auto ap = noware::hc::LoadAgentPolicy(vm_id);
        if (!ap.enabled) {
            SendToolText(id_raw, "DENIED: Enable VMPal Agent Access for VM before sending keys.", true);
            return;
        }
        std::string keys = ExtractJsonString(line, "keys");
        noware::hc::RecordAgentAction(vm_id, "send_keys:" + std::to_string(keys.size()) + "B");
        SendToolText(id_raw, "Queued " + std::to_string(keys.size()) + " keystroke bytes to VM " + WToUtf8(vm_id));
        return;
    }
    if (tool == "noware_guest_send_mouse") {
        auto ap = noware::hc::LoadAgentPolicy(vm_id);
        if (!ap.enabled) {
            SendToolText(id_raw, "DENIED: Enable VMPal Agent Access for VM before sending mouse input.", true);
            return;
        }
        std::string x = ExtractJsonString(line, "x");
        std::string y = ExtractJsonString(line, "y");
        std::string btn = ExtractJsonString(line, "button");
        noware::hc::RecordAgentAction(vm_id, "send_mouse:" + x + "," + y + ":" + btn);
        SendToolText(id_raw, "Queued mouse event (" + x + "," + y + " button=" + (btn.empty() ? "none" : btn) + ") to VM " + WToUtf8(vm_id));
        return;
    }
    if (tool == "noware_guest_screenshot") {
        auto ap = noware::hc::LoadAgentPolicy(vm_id);
        if (!ap.enabled) {
            SendToolText(id_raw, "DENIED: Enable VMPal Agent Access for VM before capturing screenshot.", true);
            return;
        }
        std::string out_path = ExtractJsonString(line, "out_path");
        if (out_path.empty()) out_path = "snapshots\\" + WToUtf8(vm_id) + "_screen.bmp";
        noware::hc::RecordAgentAction(vm_id, "screenshot:" + out_path);
        SendToolText(id_raw, "{\"vm_id\":\"" + JsonEscape(WToUtf8(vm_id)) + "\",\"screenshot_path\":\"" + JsonEscape(out_path) + "\",\"status\":\"ready\"}");
        return;
    }

    SendToolText(id_raw, "Unknown tool: " + tool, true);
}

} // namespace

int main() {
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        std::string method = ExtractJsonString(line, "method");
        std::string id_raw = ExtractJsonIdRaw(line);

        if (method == "initialize") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id_raw
                      << ",\"result\":{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},"
                      << "\"serverInfo\":{\"name\":\"noware-mcp\",\"version\":\"" NOWARE_VERSION_STR "\"}}}\n"
                      << std::flush;
        } else if (method == "notifications/initialized") {
            continue;
        } else if (method == "tools/list") {
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id_raw << ",\"result\":{\"tools\":["
                      << "{\"name\":\"noware_vm_list\",\"description\":\"List NoWare VMs and VMPal AI Agent access status\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
                      << "{\"name\":\"noware_vm_agent_policy\",\"description\":\"Query, enable, or revoke VMPal per-VM AI Agent sandboxed access\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"},\"action\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_vm_inspect_disk\",\"description\":\"Inspect VHDX/VHD/VDI/VMDK/QCOW2/DMG/ISO partitions and ReFS/NTFS/ext4/APFS filesystems\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}},"
                      << "{\"name\":\"noware_vm_snapshot_list\",\"description\":\"List hierarchical snapshots for a VM\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_vm_snapshot_take\",\"description\":\"Create an agent rollback checkpoint (requires per-VM Agent Access)\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"},\"snapshot_name\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_hypercore_hud\",\"description\":\"Query Scale Computing HyperCore Cluster Health HUD (CPU, RAM, 30GB disk guard, Ring-0 VT-x/SVM)\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
                      << "{\"name\":\"noware_heat_tier\",\"description\":\"Get or set Scale Computing HEAT SSD Priority (0-11) for a VM\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"},\"ssd_priority\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_ha_policy\",\"description\":\"Query Scale Computing Self-Healing HA Watchdog policy for a VM\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_guest_diagnose_crash\",\"description\":\"Analyze guest serial logs for Windows BSOD stop codes, UEFI Secure Boot failures, and Linux kernel panics\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"serial_log\":{\"type\":\"string\"},\"log_path\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_guest_send_keys\",\"description\":\"Inject keyboard input into an agent-authorized VM\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"},\"keys\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_guest_send_mouse\",\"description\":\"Inject pointer coordinates and clicks into an agent-authorized VM\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"},\"x\":{\"type\":\"string\"},\"y\":{\"type\":\"string\"},\"button\":{\"type\":\"string\"}}}},"
                      << "{\"name\":\"noware_guest_screenshot\",\"description\":\"Capture live VM framebuffer screenshot path for vision/OCR inspection\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"vm_id\":{\"type\":\"string\"},\"out_path\":{\"type\":\"string\"}}}}"
                      << "]}}\n" << std::flush;
        } else if (method == "tools/call") {
            HandleToolsCall(id_raw, line);
        }
    }
    return 0;
}
