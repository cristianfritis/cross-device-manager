#include "devmgr/core/diagnostics.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <string_view>

#include "devmgr/core/device_presentation.hpp"

namespace devmgr::core {
namespace {

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view trimView(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0)
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0)
        s.remove_suffix(1);
    return s;
}

bool validPcieWidth(int width) {
    return width > 0 && width != 63 && width <= 32;
}

}  // namespace

std::optional<int> parsePcieSpeedTenthsGt(std::string_view raw) {
    const std::string_view trimmed = trimView(raw);
    if (trimmed.empty()) return std::nullopt;
    const std::string lower = toLowerAscii(trimmed);
    if (lower.find("unknown") != std::string::npos) return std::nullopt;

    std::size_t i = 0;
    int whole = 0;
    bool sawDigit = false;
    while (i < trimmed.size() && std::isdigit(static_cast<unsigned char>(trimmed[i])) != 0) {
        whole = whole * 10 + (trimmed[i] - '0');
        sawDigit = true;
        ++i;
    }
    if (!sawDigit) return std::nullopt;

    int tenth = 0;
    if (i < trimmed.size() && trimmed[i] == '.') {
        ++i;
        if (i < trimmed.size() && std::isdigit(static_cast<unsigned char>(trimmed[i])) != 0) {
            tenth = trimmed[i] - '0';
        }
    }
    const int value = whole * 10 + tenth;
    return value > 0 ? std::optional<int>(value) : std::nullopt;
}

std::string formatPcieSpeed(int tenthsGt) {
    if (tenthsGt <= 0) return "unknown";
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%d.%d GT/s", tenthsGt / 10, tenthsGt % 10);
    return std::string(buf);
}

PciePowerState parsePciePowerState(std::string_view raw) {
    const std::string lower = toLowerAscii(trimView(raw));
    if (lower == "d0") return PciePowerState::D0;
    if (lower == "d3hot") return PciePowerState::D3Hot;
    if (lower == "d3cold") return PciePowerState::D3Cold;
    return PciePowerState::Unknown;
}

const char* displayPciePowerState(PciePowerState state) {
    switch (state) {
        case PciePowerState::D0:
            return "D0";
        case PciePowerState::D3Hot:
            return "D3hot";
        case PciePowerState::D3Cold:
            return "D3cold";
        case PciePowerState::Unknown:
            return "unknown";
    }
    return "unknown";
}

PcieLinkJudgment judgePcieLink(const PcieLink& link) {
    PcieLinkJudgment out;

    // Build human-readable summary regardless of whether a verdict can be judged.
    std::string currentPart = validPcieWidth(link.currentWidth)
                                  ? ("x" + std::to_string(link.currentWidth))
                                  : "unknown width";
    if (link.currentSpeedTenthsGt > 0)
        currentPart += " @ " + formatPcieSpeed(link.currentSpeedTenthsGt);

    std::string maxPart;
    if (validPcieWidth(link.maxWidth)) {
        maxPart = "device max x" + std::to_string(link.maxWidth);
        if (link.maxSpeedTenthsGt > 0) maxPart += " @ " + formatPcieSpeed(link.maxSpeedTenthsGt);
    }
    if (link.upstreamMaxWidth && validPcieWidth(*link.upstreamMaxWidth)) {
        if (!maxPart.empty()) maxPart += ", ";
        maxPart += "slot max x" + std::to_string(*link.upstreamMaxWidth);
        if (link.upstreamMaxSpeedTenthsGt && *link.upstreamMaxSpeedTenthsGt > 0) {
            maxPart += " @ " + formatPcieSpeed(*link.upstreamMaxSpeedTenthsGt);
        }
    }
    out.linkSummary = maxPart.empty() ? currentPart : (currentPart + " (" + maxPart + ")");

    if (link.powerState != PciePowerState::D0) {
        out.verdict = PcieLinkVerdict::NotJudged;
        out.statusLabel =
            std::string("Not judged (power state ") + displayPciePowerState(link.powerState) + ")";
        return out;
    }
    if (!validPcieWidth(link.currentWidth) || !validPcieWidth(link.maxWidth) ||
        !link.upstreamMaxWidth || !validPcieWidth(*link.upstreamMaxWidth)) {
        out.verdict = PcieLinkVerdict::NotJudged;
        out.statusLabel = "Not judged (upstream or link width unavailable)";
        return out;
    }

    out.effectiveMaxWidth = std::min(link.maxWidth, *link.upstreamMaxWidth);
    if (link.maxSpeedTenthsGt > 0 && link.upstreamMaxSpeedTenthsGt &&
        *link.upstreamMaxSpeedTenthsGt > 0) {
        out.effectiveMaxSpeedTenthsGt =
            std::min(link.maxSpeedTenthsGt, *link.upstreamMaxSpeedTenthsGt);
    } else if (link.maxSpeedTenthsGt > 0) {
        out.effectiveMaxSpeedTenthsGt = link.maxSpeedTenthsGt;
    }

    if (link.currentWidth < out.effectiveMaxWidth) {
        out.verdict = PcieLinkVerdict::Degraded;
        out.statusLabel = "Degraded — negotiated x" + std::to_string(link.currentWidth) + " of x" +
                          std::to_string(out.effectiveMaxWidth) + " effective maximum";
    } else if (link.maxWidth > *link.upstreamMaxWidth) {
        out.verdict = PcieLinkVerdict::LimitedBySlot;
        out.statusLabel = "Limited by slot (x" + std::to_string(*link.upstreamMaxWidth) +
                          " slot for x" + std::to_string(link.maxWidth) + " device)";
    } else {
        out.verdict = PcieLinkVerdict::Normal;
        out.statusLabel = "Normal (x" + std::to_string(link.currentWidth) + ")";
    }

    if (out.effectiveMaxSpeedTenthsGt > 0 && link.currentSpeedTenthsGt > 0 &&
        link.currentSpeedTenthsGt < out.effectiveMaxSpeedTenthsGt) {
        out.speedBelowEffectiveMax = true;
        out.speedNote = "Link speed is " + formatPcieSpeed(link.currentSpeedTenthsGt) +
                        " (effective max " + formatPcieSpeed(out.effectiveMaxSpeedTenthsGt) +
                        "; idle power saving is normal)";
    }
    return out;
}

std::optional<IommuGroupSummary> summarizeIommuGroup(const Device& target,
                                                     std::span<const Device> allDevices) {
    if (!target.iommuGroup || target.iommuGroup->groupId < 0) return std::nullopt;
    IommuGroupSummary out;
    out.groupId = target.iommuGroup->groupId;
    out.totalMemberCount = std::max(1, target.iommuGroup->memberCount);

    for (const auto& d : allDevices) {
        if (d.id == target.id) continue;
        if (!d.iommuGroup || d.iommuGroup->groupId != out.groupId) continue;
        out.peerNames.push_back(displayDeviceName(d));
    }
    std::ranges::sort(out.peerNames);
    const int listed = 1 + static_cast<int>(out.peerNames.size());
    out.unlistedCount = std::max(0, out.totalMemberCount - listed);
    return out;
}

bool isExpectedWithoutDriver(const Device& device) {
    if (device.bus == BusType::Platform && device.hardwareId.empty()) return true;
    const std::string lowerHw = toLowerAscii(device.hardwareId);
    // PCI base class 06 = Bridge device (06:00 host bridge, 06:01 ISA, 06:04 PCI-PCI bridge,
    // 06:80 other bridge), 08:06 = IOMMU.
    if (device.bus == BusType::Pci && (lowerHw.find("bc06") != std::string::npos ||
                                       lowerHw.find("bc08sc06") != std::string::npos)) {
        return true;
    }
    if (const auto it = device.properties.find("ID_PCI_CLASS_FROM_DATABASE");
        it != device.properties.end()) {
        const std::string cls = toLowerAscii(it->second);
        if (cls.find("bridge") != std::string::npos) return true;
    }
    const std::string name = toLowerAscii(displayDeviceName(device));
    return name.find("host bridge") != std::string::npos ||
           name.find("data fabric") != std::string::npos ||
           name.find("iommu") != std::string::npos || name.find("pci bridge") != std::string::npos;
}

DriverDiagnosticBadge judgeDriverBadge(const Device& device, DisabledLookupState disabledState) {
    if (device.boundDriver && !device.boundDriver->empty()) return DriverDiagnosticBadge::None;
    if (device.status == DeviceStatus::Disabled || disabledState == DisabledLookupState::Disabled) {
        return DriverDiagnosticBadge::None;
    }
    // Part A.2 rule: Unknown disabled state NEVER emits a warning.
    if (disabledState == DisabledLookupState::Unknown) return DriverDiagnosticBadge::None;
    if (isExpectedWithoutDriver(device)) return DriverDiagnosticBadge::None;
    if (!device.aliasModules.has_value()) return DriverDiagnosticBadge::None;
    return device.aliasModules->empty() ? DriverDiagnosticBadge::NoDriverInKernel
                                        : DriverDiagnosticBadge::NotBoundModuleAvailable;
}

std::optional<ProblemDiagnostic> describeWindowsProblemCode(std::uint32_t problemCode) {
    if (problemCode == 0U) return std::nullopt;
    auto make = [problemCode](const char* summary, const char* guidance) {
        return ProblemDiagnostic{.code = problemCode,
                                 .summary = "Code " + std::to_string(problemCode) + ": " + summary,
                                 .guidance = guidance};
    };
    switch (problemCode) {
        case 1:
            return make("Device is not configured correctly",
                        "Update or reinstall the driver for this device.");
        case 3:
            return make("Driver may be corrupted or system is low on memory",
                        "Reinstall the driver or free system memory and restart.");
        case 10:
            return make("Device cannot start",
                        "Check cable/power connection, firmware, or update the device driver.");
        case 12:
            return make("Cannot find enough free resources to use",
                        "Check for hardware resource conflicts or update BIOS/UEFI firmware.");
        case 14:
            return make("Restart required before device can work properly",
                        "Restart the computer to finish applying device changes.");
        case 18:
            return make("Reinstall the drivers for this device",
                        "Uninstall and reinstall the device driver.");
        case 19:
            return make("Registry configuration information is incomplete or damaged",
                        "Reinstall the driver or restore system configuration.");
        case 21:
            return make("System is removing this device",
                        "Wait briefly or restart the computer to complete removal.");
        case 22:
            return make("Device is disabled",
                        "Enable the device in Device Manager if it should be active.");
        case 24:
            return make("Device is not present, not working properly, or missing drivers",
                        "Verify physical attachment and reinstall drivers if present.");
        case 28:
            return make("Drivers for this device are not installed",
                        "Install the matching driver package from the hardware vendor.");
        case 29:
            return make("Device is disabled in system firmware (BIOS/UEFI)",
                        "Enable the device in BIOS/UEFI firmware settings.");
        case 31:
            return make("Device is not working properly because its driver could not load",
                        "Update or reinstall the device driver and check system event logs.");
        case 32:
            return make("Driver service for this device has been disabled",
                        "Re-enable the driver service or reinstall the driver package.");
        case 33:
            return make("System cannot determine which resources are required",
                        "Update BIOS/UEFI firmware or check vendor hardware documentation.");
        case 34:
            return make("System cannot determine device settings",
                        "Consult hardware documentation for manual configuration requirements.");
        case 35:
            return make("System firmware lacks information to configure this device",
                        "Update the motherboard BIOS/UEFI firmware.");
        case 36:
            return make("Device requested a PCI interrupt that is configured for ISA",
                        "Check BIOS/UEFI IRQ settings or update system firmware.");
        case 37:
            return make("Device driver failed to initialize",
                        "Reinstall or update the device driver.");
        case 38:
            return make("Previous instance of the device driver is still in memory",
                        "Restart the computer to unload the previous driver instance.");
        case 39:
            return make("Driver may be corrupted or missing",
                        "Reinstall the driver package for this device.");
        case 40:
            return make("Cannot access hardware because service key information is missing",
                        "Reinstall the driver package to restore its service registration.");
        case 41:
            return make("Driver loaded successfully, but the hardware device was not found",
                        "Verify the hardware is seated/connected or reinstall the driver.");
        case 42:
            return make("Duplicate device already running in the system",
                        "Restart the computer to clear the duplicate device instance.");
        case 43:
            return make("Device stopped after reporting hardware or firmware problems",
                        "Check hardware health, cables, power, and update firmware/drivers.");
        case 44:
            return make("An application or service shut down this hardware device",
                        "Restart the computer to restore normal operation.");
        case 45:
            return make("Hardware device is currently not connected to the computer",
                        "Reconnect the device to inspect or use it.");
        case 46:
            return make("Cannot gain access because the operating system is shutting down",
                        "Device will be available after the next startup.");
        case 47:
            return make("Device has been prepared for safe removal",
                        "Unplug and reconnect the device, or restart the computer.");
        case 48:
            return make("Driver software has been blocked due to known compatibility issues",
                        "Obtain an updated compatible driver from the hardware vendor.");
        case 49:
            return make("System registry hive exceeded its size limit",
                        "Remove unused devices and check system registry health.");
        case 50:
            return make("Cannot apply all properties for this device",
                        "Update the device driver or check hardware compatibility.");
        case 51:
            return make("Device is waiting on another device or set of devices to start",
                        "Inspect parent or dependent devices for errors first.");
        case 52:
            return make("Digital signature for the device drivers cannot be verified",
                        "Install a properly signed driver compatible with Secure Boot.");
        case 53:
            return make("Device has been reserved for use by the kernel debugger",
                        "Disable kernel debugging on this port to return it to normal use.");
        case 54:
            return make("Device failed and has been reset",
                        "Check firmware and driver updates if resets recur.");
        case 56:
            return make("System is still setting up the class configuration for this device",
                        "Wait for setup to finish or restart the computer.");
        case 57:
            return make("Device cannot start due to incompatible system or firmware configuration",
                        "Check hardware compatibility and BIOS/UEFI settings.");
        default:
            return make("Device reported a hardware or driver problem",
                        "Inspect device driver, firmware, and system event logs.");
    }
}

}  // namespace devmgr::core
