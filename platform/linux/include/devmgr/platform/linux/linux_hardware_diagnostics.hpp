#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "devmgr/core/models.hpp"

struct kmod_ctx;

namespace devmgr::platform_linux {

// Per-enumeration caches so upstream PCIe port attributes and IOMMU group
// member counts are each read at most once per scan pass.
struct PcieUpstreamInfo {
    std::optional<int> maxWidth;
    std::optional<int> maxSpeedTenthsGt;
};

struct HardwareDiagPassCache {
    std::unordered_map<std::string, PcieUpstreamInfo> upstreamPcie;
    std::unordered_map<int, int> iommuMemberCount;
};

// Reads PCIe link width/speed/power_state and upstream port maxima from sysfs.
// Returns nullopt if the device does not expose PCIe link attributes.
std::optional<core::PcieLink> readSysfsPcieLink(const std::filesystem::path& devicePath,
                                                HardwareDiagPassCache& cache);

// Reads IOMMU group ID and device count from `<devicePath>/iommu_group`.
// Returns nullopt if the device has no IOMMU group link.
std::optional<core::IommuGroupRef> readSysfsIommuGroup(const std::filesystem::path& devicePath,
                                                       HardwareDiagPassCache& cache);

// Resolves kernel module aliases matching `modalias` via libkmod. Returns
// sorted, deduplicated module names (empty vector when none match); returns
// nullopt when `ctx == nullptr` or `modalias.empty()`.
std::optional<std::vector<std::string>> lookupKmodAliases(kmod_ctx* ctx,
                                                          const std::string& modalias);

}  // namespace devmgr::platform_linux
