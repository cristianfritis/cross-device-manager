#include "devmgr/core/diagnostic_report.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/diagnostics.hpp"

namespace devmgr::core {
namespace {

bool isSensitivePropertyKey(std::string_view key) {
    static const std::unordered_set<std::string_view> kExactKeys = {
        "ID_SERIAL",
        "ID_SERIAL_SHORT",
        "ID_WWN",
        "ID_WWN_WITH_EXTENSION",
        "ID_FS_UUID",
        "ID_FS_UUID_ENC",
        "ID_PART_ENTRY_UUID",
        "ID_PART_TABLE_UUID",
        "ID_NET_NAME_MAC",
        "ID_NET_NAME_ONBOARD",
        "DEVLINKS",
        "HOSTNAME",
        "SSID",
    };
    if (kExactKeys.contains(key)) return true;
    std::string upper(key);
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return upper.find("SERIAL") != std::string::npos || upper.find("UUID") != std::string::npos ||
           upper.find("MAC") != std::string::npos || upper.find("WWN") != std::string::npos ||
           upper.find("SSID") != std::string::npos;
}

}  // namespace

std::string redactSensitiveText(std::string_view input) {
    if (input.empty()) return {};
    std::string out(input);
    // UUID: 8-4-4-4-12 hex.
    static const std::regex kUuidRegex(
        R"(\b[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\b)");
    out = std::regex_replace(out, kUuidRegex, "[REDACTED:uuid]");

    // MAC address: 6 colon- or dash-separated hex octets.
    static const std::regex kMacRegex(R"(\b([0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}\b)");
    out = std::regex_replace(out, kMacRegex, "[REDACTED:mac]");

    // Linux/macOS/Windows user home directories.
    static const std::regex kUnixHomeRegex(R"(/(home|Users)/[^/\s"']+)");
    out = std::regex_replace(out, kUnixHomeRegex, "/$1/[REDACTED:user]");

    static const std::regex kWinHomeRegex(R"(([A-Za-z]:\\Users\\)[^\\\s"']+)");
    out = std::regex_replace(out, kWinHomeRegex, "$1[REDACTED:user]");

    return out;
}

Device redactDevice(const Device& device) {
    Device out = device;
    if (!out.serial.empty()) out.serial = "[REDACTED:serial]";
    out.name = redactSensitiveText(out.name);
    out.nativeId = redactSensitiveText(out.nativeId);
    if (out.errorNote) *out.errorNote = redactSensitiveText(*out.errorNote);
    if (out.problem) {
        out.problem->summary = redactSensitiveText(out.problem->summary);
        out.problem->guidance = redactSensitiveText(out.problem->guidance);
    }
    for (auto& [k, v] : out.properties) {
        if (isSensitivePropertyKey(k)) {
            v = "[REDACTED]";
        } else {
            v = redactSensitiveText(v);
        }
    }
    return out;
}

DiagnosticReportInput prepareDiagnosticReport(const DiagnosticReportInput& input,
                                              RedactionOptions options) {
    DiagnosticReportInput out = input;
    if (!options.redactSensitive) return out;
    if (out.system) {
        out.system->osVersion = redactSensitiveText(out.system->osVersion);
        out.system->kernelVersion = redactSensitiveText(out.system->kernelVersion);
    }
    for (auto& d : out.devices) d = redactDevice(d);
    for (auto& p : out.updateProviders) p.reason = redactSensitiveText(p.reason);
    return out;
}

std::string renderDiagnosticReportJson(const DiagnosticReportInput& report, bool redacted) {
    nlohmann::ordered_json root;
    root["schema_version"] = 1;
    root["app_version"] = report.appVersion;
    root["generated_at_utc"] = report.generatedAtUtc;
    root["redacted"] = redacted;

    if (report.system) {
        nlohmann::ordered_json sys;
        sys["os_version"] = report.system->osVersion;
        sys["kernel_version"] = report.system->kernelVersion;
        sys["secure_boot"] = report.system->secureBoot.has_value()
                                 ? (*report.system->secureBoot ? "enabled" : "disabled")
                                 : "unknown";
        sys["lockdown_mode"] = report.system->lockdownMode;
        sys["reboot_pending"] = report.system->rebootPending;
        root["system"] = std::move(sys);
    }

    auto devs = nlohmann::ordered_json::array();
    for (const auto& d : report.devices) {
        nlohmann::ordered_json dj;
        dj["id"] = d.id.value;
        dj["name"] = displayDeviceName(d);
        dj["bus"] = to_string(d.bus);
        dj["status"] = to_string(d.status);
        if (!d.vendorId.empty() || !d.productId.empty()) {
            dj["vid_pid"] = d.vendorId + ":" + d.productId;
        }
        if (d.boundDriver && !d.boundDriver->empty()) dj["driver"] = *d.boundDriver;
        if (!d.serial.empty()) dj["serial"] = d.serial;
        if (d.pcieLink) {
            const auto j = judgePcieLink(*d.pcieLink);
            dj["pcie"] = {{"link", j.linkSummary}, {"status", j.statusLabel}};
        }
        if (const auto iommu = summarizeIommuGroup(d, report.devices)) {
            dj["iommu_group"] = {{"group_id", iommu->groupId},
                                 {"members", iommu->totalMemberCount}};
        }
        if (d.problem) {
            dj["problem"] = {{"code", d.problem->code}, {"summary", d.problem->summary}};
        }
        if (d.aliasModules && !d.aliasModules->empty()) {
            dj["candidate_modules"] = *d.aliasModules;
        }
        devs.push_back(std::move(dj));
    }
    root["devices"] = std::move(devs);

    auto mods = nlohmann::ordered_json::array();
    for (const auto& m : report.modules) {
        mods.push_back(nlohmann::ordered_json{
            {"name", m.name}, {"size_bytes", m.sizeBytes}, {"ref_count", m.refCount}});
    }
    root["loaded_modules"] = std::move(mods);

    auto provs = nlohmann::ordered_json::array();
    for (const auto& p : report.updateProviders) {
        nlohmann::ordered_json pj{
            {"id", p.id}, {"available", p.available}, {"candidate_count", p.candidateCount}};
        if (p.version && !p.version->empty()) pj["version"] = *p.version;
        if (!p.reason.empty()) pj["reason"] = p.reason;
        provs.push_back(std::move(pj));
    }
    root["update_providers"] = std::move(provs);
    return root.dump(2);
}

std::string renderDiagnosticReportMarkdown(const DiagnosticReportInput& report, bool redacted) {
    std::ostringstream out;
    out << "# Cross-Device Manager Diagnostic Report\n\n";
    out << "- **Version:** " << report.appVersion << "\n";
    if (!report.generatedAtUtc.empty()) {
        out << "- **Generated (UTC):** " << report.generatedAtUtc << "\n";
    }
    out << "- **Privacy redaction:** "
        << (redacted ? "enabled (serials, MACs, UUIDs, home paths redacted)"
                     : "DISABLED (--no-redact)")
        << "\n\n";

    if (report.system) {
        out << "## System\n\n";
        out << "- **OS:** " << report.system->osVersion << "\n";
        out << "- **Kernel:** " << report.system->kernelVersion << "\n";
        out << "- **Secure Boot:** "
            << (report.system->secureBoot.has_value()
                    ? (*report.system->secureBoot ? "enabled" : "disabled")
                    : "unknown")
            << "\n";
        out << "- **Lockdown:** " << report.system->lockdownMode << "\n";
        out << "- **Reboot pending:** " << (report.system->rebootPending ? "yes" : "no") << "\n\n";
    }

    out << "## Devices (" << report.devices.size() << ")\n\n";
    if (report.devices.empty()) {
        out << "_No devices enumerated._\n\n";
    } else {
        out << "| Name | Bus | Status | Driver | Diagnostics |\n";
        out << "|---|---|---|---|---|\n";
        for (const auto& d : report.devices) {
            std::string diag;
            if (d.problem) diag += d.problem->summary;
            if (d.pcieLink) {
                const auto j = judgePcieLink(*d.pcieLink);
                if (!diag.empty()) diag += "; ";
                diag += "PCIe " + j.linkSummary + " (" + j.statusLabel + ")";
            }
            if ((!d.boundDriver || d.boundDriver->empty()) && d.aliasModules &&
                !d.aliasModules->empty()) {
                if (!diag.empty()) diag += "; ";
                diag += "candidates: ";
                for (std::size_t i = 0; i < d.aliasModules->size(); ++i) {
                    if (i > 0) diag += ", ";
                    diag += (*d.aliasModules)[i];
                }
            }
            out << "| " << displayDeviceName(d) << " | " << displayBus(d.bus) << " | "
                << to_string(d.status) << " | "
                << (d.boundDriver && !d.boundDriver->empty() ? *d.boundDriver : "-") << " | "
                << (diag.empty() ? "-" : diag) << " |\n";
        }
        out << "\n";
    }

    if (!report.modules.empty()) {
        out << "## Loaded Kernel Modules (" << report.modules.size() << ")\n\n";
        for (std::size_t i = 0; i < report.modules.size(); ++i) {
            if (i > 0) out << ", ";
            out << "`" << report.modules[i].name << "`";
        }
        out << "\n\n";
    }

    if (!report.updateProviders.empty()) {
        out << "## Update Providers\n\n";
        for (const auto& p : report.updateProviders) {
            out << "- **" << p.id << ":** " << (p.available ? "available" : "unavailable");
            if (p.version && !p.version->empty()) out << " (" << *p.version << ")";
            if (!p.reason.empty()) out << " — " << p.reason;
            out << "\n";
        }
        out << "\n";
    }
    return out.str();
}

}  // namespace devmgr::core
