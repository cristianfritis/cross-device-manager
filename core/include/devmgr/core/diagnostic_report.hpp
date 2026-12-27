#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "devmgr/core/models.hpp"
#include "devmgr/core/update_models.hpp"

namespace devmgr::core {

// Offline diagnostic report builder & privacy redaction engine (A02).
// Pure core module shared by CLI, GUI, and TUI export paths. Redacts serial
// numbers, MAC addresses, UUIDs, WWNs, and user home paths by default.

struct DiagnosticReportSystem {
    std::string osVersion;
    std::string kernelVersion;
    std::optional<bool> secureBoot;
    std::string lockdownMode = "none";
    bool rebootPending = false;
};

struct DiagnosticReportProvider {
    std::string id;
    bool available = false;
    std::optional<std::string> version;
    std::string reason;
    std::size_t candidateCount = 0;
};

struct DiagnosticReportInput {
    std::string appVersion;
    std::string generatedAtUtc;
    std::optional<DiagnosticReportSystem> system;
    std::vector<Device> devices;
    std::vector<LoadedModule> modules;
    std::vector<DiagnosticReportProvider> updateProviders;
};

struct RedactionOptions {
    bool redactSensitive = true;
};

// Redacts MAC addresses, UUIDs, and user home directory paths in arbitrary text.
std::string redactSensitiveText(std::string_view input);

// Returns a copy of `device` with serial numbers and sensitive property keys
// redacted (preserving VID:PID, bus, PCIe/IOMMU/problem diagnostics, and
// driver names needed for offline troubleshooting).
Device redactDevice(const Device& device);

// Applies redaction (when options.redactSensitive == true) to the whole input.
DiagnosticReportInput prepareDiagnosticReport(const DiagnosticReportInput& input,
                                              RedactionOptions options = {});

// Renders a prepared report as stable pretty-printed JSON.
std::string renderDiagnosticReportJson(const DiagnosticReportInput& report, bool redacted);

// Renders a prepared report as concise, shareable GitHub-Flavored Markdown.
std::string renderDiagnosticReportMarkdown(const DiagnosticReportInput& report, bool redacted);

}  // namespace devmgr::core
