#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/features.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace noware::net {
void AddNatPortForward(const features::PortForwardRule& rule);
}

namespace noware::features {

namespace {

std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace((unsigned char)s[a])) ++a;
    size_t b = s.size();
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::string StripQuotes(const std::string& s) {
    std::string t = Trim(s);
    if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') || (t.front() == '\'' && t.back() == '\''))) {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

int LeadingSpaces(const std::string& s) {
    int n = 0;
    for (char c : s) {
        if (c == ' ') ++n;
        else if (c == '\t') n += 2;
        else break;
    }
    return n;
}

bool ParsePortSpec(const std::string& raw, DockerPortMap& out) {
    std::string t = StripQuotes(raw);
    if (!t.empty() && t[0] == '-') t = StripQuotes(t.substr(1));
    out.proto = "tcp";
    auto slash = t.find('/');
    if (slash != std::string::npos) {
        out.proto = t.substr(slash + 1);
        t = t.substr(0, slash);
    }
    auto colon = t.rfind(':');
    if (colon != std::string::npos) {
        std::string hostStr = t.substr(0, colon);
        auto ipColon = hostStr.rfind(':');
        if (ipColon != std::string::npos) hostStr = hostStr.substr(ipColon + 1);
        std::string contStr = t.substr(colon + 1);
        int hp = std::atoi(hostStr.c_str());
        int cp = std::atoi(contStr.c_str());
        if (hp > 0 && hp <= 65535 && cp > 0 && cp <= 65535) {
            out.host_port = (uint16_t)hp;
            out.container_port = (uint16_t)cp;
            return true;
        }
    } else {
        int p = std::atoi(t.c_str());
        if (p > 0 && p <= 65535) {
            out.host_port = (uint16_t)p;
            out.container_port = (uint16_t)p;
            return true;
        }
    }
    return false;
}

} // namespace

bool ParseDockerComposeFile(const std::wstring& path, DockerProjectSpec& out, std::string* err) {
    std::ifstream f{fs::path(path)};
    if (!f) {
        if (err) *err = "Cannot open docker-compose file.";
        return false;
    }

    out = DockerProjectSpec{};
    fs::path p(path);
    out.source_path = path;
    out.project_dir = p.parent_path().wstring();
    out.project_name = p.parent_path().filename().string();
    if (out.project_name.empty()) out.project_name = "noware-compose";

    bool in_services = false;
    int services_indent = -1;
    int service_indent = -1;
    std::string sub_section; // "ports", "volumes", "environment"
    DockerServiceSpec* cur = nullptr;

    std::string line;
    while (std::getline(f, line)) {
        // Strip comments (outside quotes, simple scan)
        auto hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        std::string trimmed = Trim(line);
        if (trimmed.empty()) continue;

        int indent = LeadingSpaces(line);
        if (indent == 0) {
            if (trimmed == "services:") {
                in_services = true;
                services_indent = 0;
                service_indent = -1;
                cur = nullptr;
                sub_section.clear();
            } else {
                in_services = false;
                cur = nullptr;
                sub_section.clear();
            }
            continue;
        }

        if (!in_services) continue;

        if (service_indent < 0 && trimmed.back() == ':') {
            service_indent = indent;
        }

        if (indent == service_indent && trimmed.back() == ':') {
            DockerServiceSpec svc{};
            svc.name = trimmed.substr(0, trimmed.size() - 1);
            svc.container_id = "nw-" + svc.name;
            out.services.push_back(std::move(svc));
            cur = &out.services.back();
            sub_section.clear();
            continue;
        }

        if (!cur) continue;

        if (trimmed.rfind("image:", 0) == 0) {
            cur->image = StripQuotes(trimmed.substr(6));
            sub_section.clear();
        } else if (trimmed.rfind("build:", 0) == 0) {
            if (cur->image.empty()) cur->image = "local-build:" + cur->name;
            sub_section.clear();
        } else if (trimmed == "ports:") {
            sub_section = "ports";
        } else if (trimmed == "volumes:") {
            sub_section = "volumes";
        } else if (trimmed == "environment:") {
            sub_section = "environment";
        } else if (trimmed[0] == '-') {
            std::string val = StripQuotes(trimmed.substr(1));
            if (sub_section == "ports") {
                DockerPortMap pm{};
                if (ParsePortSpec(val, pm)) {
                    cur->ports.push_back(pm);
                    // Auto-register into SLIRP NAT Port Forwarding!
                    net::AddNatPortForward({
                        pm.proto, pm.host_port, "10.0.2.15", pm.container_port,
                        "Docker:" + cur->name + " :" + std::to_string(pm.host_port) + "->" + std::to_string(pm.container_port),
                        true
                    });
                }
            } else if (sub_section == "volumes") {
                cur->volumes.push_back(val);
            } else if (sub_section == "environment") {
                cur->environment.push_back(val);
            }
        } else if (sub_section == "environment" && trimmed.find(':') != std::string::npos) {
            cur->environment.push_back(trimmed);
        } else if (trimmed.back() == ':') {
            sub_section.clear();
        }
    }

    if (out.services.empty()) {
        if (err) *err = "No services found in docker-compose file.";
        return false;
    }
    return true;
}

bool ParseDockerfile(const std::wstring& path, DockerProjectSpec& out, std::string* err) {
    std::ifstream f{fs::path(path)};
    if (!f) {
        if (err) *err = "Cannot open Dockerfile.";
        return false;
    }

    out = DockerProjectSpec{};
    fs::path p(path);
    out.source_path = path;
    out.project_dir = p.parent_path().wstring();
    out.project_name = p.parent_path().filename().string();
    if (out.project_name.empty()) out.project_name = "dockerfile-app";

    DockerServiceSpec svc{};
    svc.name = out.project_name;
    svc.container_id = "nw-" + svc.name;
    svc.image = "alpine:3.24";

    std::string line;
    while (std::getline(f, line)) {
        std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;
        std::string upper = t;
        for (char& c : upper) c = (char)std::toupper((unsigned char)c);
        if (upper.rfind("FROM ", 0) == 0) {
            svc.image = Trim(t.substr(5));
        } else if (upper.rfind("EXPOSE ", 0) == 0) {
            std::istringstream iss(t.substr(7));
            std::string tok;
            while (iss >> tok) {
                DockerPortMap pm{};
                if (ParsePortSpec(tok, pm)) {
                    svc.ports.push_back(pm);
                    net::AddNatPortForward({
                        pm.proto, pm.host_port, "10.0.2.15", pm.container_port,
                        "Dockerfile:" + svc.name + " :" + std::to_string(pm.host_port),
                        true
                    });
                }
            }
        } else if (upper.rfind("ENV ", 0) == 0) {
            svc.environment.push_back(Trim(t.substr(4)));
        }
    }

    out.services.push_back(std::move(svc));
    return true;
}

} // namespace noware::features
