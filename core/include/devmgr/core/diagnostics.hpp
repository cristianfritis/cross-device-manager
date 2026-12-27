#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "devmgr/core/models.hpp"

namespace devmgr::core {

// Pure read-only hardware diagnostic parsers, judges, and wording (S05 /
// diag-hardware). Platform backends populate raw facts on core::Device; this
// module computes every verdict once so GUI, TUI, and CLI agree identically.

// ---- PCIe link diagnostics --------------------------------------------------

// Parses sysfs PCIe speed strings such as "8.0 GT/s PCIe", "16.0 GT/s PCIe",
// "2.5 GT/s PCIe" into integer tenths of GT/s (80, 160, 25). Returns nullopt
// for "Unknown" or malformed text.
std::optional<int> parsePcieSpeedTenthsGt(std::string_view raw);

// Formats tenths of GT/s (e.g. 80 -> "8.0 GT/s", 25 -> "2.5 GT/s").
std::string formatPcieSpeed(int tenthsGt);

// Parses sysfs PCIe power_state ("D0", "D3hot", "D3cold").
PciePowerState parsePciePowerState(std::string_view raw);
const char* displayPciePowerState(PciePowerState state);

enum class PcieLinkVerdict { NotJudged, Normal, LimitedBySlot, Degraded };

struct PcieLinkJudgment {
    PcieLinkVerdict verdict = PcieLinkVerdict::NotJudged;
    int effectiveMaxWidth = 0;
    int effectiveMaxSpeedTenthsGt = 0;
    bool speedBelowEffectiveMax = false;
    std::string statusLabel;
    std::string linkSummary;
    std::optional<std::string> speedNote;
};

// Judges PCIe link width against the effective maximum min(device max,
// upstream port max). Only width below effective max while D0 and link-up
// produces Degraded (warning). Speed alone is informational only (never a
// warning, since idle links legitimately down-clock).
PcieLinkJudgment judgePcieLink(const PcieLink& link);

// ---- IOMMU group peer summary -----------------------------------------------

struct IommuGroupSummary {
    int groupId = -1;
    int totalMemberCount = 0;
    std::vector<std::string> peerNames;
    int unlistedCount = 0;
};

// Resolves IOMMU group membership for `target` against the full enumerated
// snapshot. Returns nullopt when `target.iommuGroup` is unset.
std::optional<IommuGroupSummary> summarizeIommuGroup(const Device& target,
                                                     std::span<const Device> allDevices);

// ---- Driver availability / unbound diagnostics ------------------------------

// Whether we know whether the user intentionally disabled this device via
// devmgr. Unknown NEVER produces a warning (covers degraded daemon, CLI
// inventory without daemon contact, and read-only platforms).
enum class DisabledLookupState { Disabled, NotDisabled, Unknown };

enum class DriverDiagnosticBadge { None, NotBoundModuleAvailable, NoDriverInKernel };

// True for devices that normally operate without a bound driver (PCI host
// bridges, PCI-to-PCI bridges handled by the PCI core, or platform devices
// with no modalias).
bool isExpectedWithoutDriver(const Device& device);

// Classifies an unbound device's driver availability.
DriverDiagnosticBadge judgeDriverBadge(const Device& device, DisabledLookupState disabledState);

// ---- Windows Device Manager problem codes (CM_PROB_*) -----------------------

// Maps a nonzero Windows CM_PROB_* code to a concise human-readable summary
// and read-only guidance. Returns nullopt for code 0 (no problem).
std::optional<ProblemDiagnostic> describeWindowsProblemCode(std::uint32_t problemCode);

}  // namespace devmgr::core
