#include "devmgr/platform/linux/linux_hardware_diagnostics.hpp"

#include <libkmod.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <string>
#include <string_view>

#include "devmgr/core/diagnostics.hpp"

namespace devmgr::platform_linux {
namespace fs = std::filesystem;

namespace {

std::optional<std::string> readFirstLine(const fs::path& file) {
    std::ifstream in(file);
    if (!in.is_open()) return std::nullopt;
    std::string line;
    if (!std::getline(in, line)) return std::nullopt;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

std::optional<int> readIntAttr(const fs::path& file) {
    const auto line = readFirstLine(file);
    if (!line || line->empty()) return std::nullopt;
    int value = 0;
    const char* begin = line->data();
    const char* end = begin + line->size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) return std::nullopt;
    return value;
}

std::optional<int> readSpeedAttr(const fs::path& file) {
    const auto line = readFirstLine(file);
    if (!line) return std::nullopt;
    return core::parsePcieSpeedTenthsGt(*line);
}

PcieUpstreamInfo readUpstreamCached(const fs::path& parentPath, HardwareDiagPassCache& cache) {
    const std::string key = parentPath.string();
    if (const auto it = cache.upstreamPcie.find(key); it != cache.upstreamPcie.end()) {
        return it->second;
    }
    PcieUpstreamInfo info;
    info.maxWidth = readIntAttr(parentPath / "max_link_width");
    info.maxSpeedTenthsGt = readSpeedAttr(parentPath / "max_link_speed");
    cache.upstreamPcie.emplace(key, info);
    return info;
}

int countDirectoryEntries(const fs::path& dir) {
    std::error_code ec;
    int count = 0;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        (void)entry;
        ++count;
    }
    return ec ? 0 : count;
}

}  // namespace

std::optional<core::PcieLink> readSysfsPcieLink(const fs::path& devicePath,
                                                HardwareDiagPassCache& cache) {
    const auto curWidth = readIntAttr(devicePath / "current_link_width");
    const auto maxWidth = readIntAttr(devicePath / "max_link_width");
    const auto curSpeed = readSpeedAttr(devicePath / "current_link_speed");
    const auto maxSpeed = readSpeedAttr(devicePath / "max_link_speed");
    if (!curWidth && !maxWidth && !curSpeed && !maxSpeed) return std::nullopt;

    core::PcieLink link;
    link.currentWidth = curWidth.value_or(0);
    link.maxWidth = maxWidth.value_or(0);
    link.currentSpeedTenthsGt = curSpeed.value_or(0);
    link.maxSpeedTenthsGt = maxSpeed.value_or(0);
    if (const auto pwr = readFirstLine(devicePath / "power_state")) {
        link.powerState = core::parsePciePowerState(*pwr);
    }

    const fs::path parent = devicePath.parent_path();
    if (!parent.empty() && parent != devicePath) {
        const PcieUpstreamInfo upstream = readUpstreamCached(parent, cache);
        link.upstreamMaxWidth = upstream.maxWidth;
        link.upstreamMaxSpeedTenthsGt = upstream.maxSpeedTenthsGt;
    }
    return link;
}

std::optional<core::IommuGroupRef> readSysfsIommuGroup(const fs::path& devicePath,
                                                       HardwareDiagPassCache& cache) {
    std::error_code ec;
    const fs::path groupLink = devicePath / "iommu_group";
    if (!fs::is_symlink(groupLink, ec)) return std::nullopt;
    const fs::path target = fs::read_symlink(groupLink, ec);
    if (ec || target.empty()) return std::nullopt;

    const std::string groupName = target.filename().string();
    int groupId = -1;
    const auto [ptr, parseEc] =
        std::from_chars(groupName.data(), groupName.data() + groupName.size(), groupId);
    if (parseEc != std::errc{} || ptr != groupName.data() + groupName.size() || groupId < 0) {
        return std::nullopt;
    }

    int memberCount = 0;
    if (const auto it = cache.iommuMemberCount.find(groupId); it != cache.iommuMemberCount.end()) {
        memberCount = it->second;
    } else {
        const fs::path resolved = target.is_absolute() ? target : (devicePath / target);
        memberCount = countDirectoryEntries(resolved / "devices");
        cache.iommuMemberCount.emplace(groupId, memberCount);
    }

    return core::IommuGroupRef{.groupId = groupId, .memberCount = memberCount};
}

std::optional<std::vector<std::string>> lookupKmodAliases(kmod_ctx* ctx,
                                                          const std::string& modalias) {
    if (ctx == nullptr || modalias.empty()) return std::nullopt;
    kmod_list* list = nullptr;
    if (kmod_module_new_from_lookup(ctx, modalias.c_str(), &list) < 0) {
        return std::nullopt;
    }
    std::vector<std::string> names;
    kmod_list* entry = nullptr;
    kmod_list_foreach(entry, list) {
        kmod_module* mod = kmod_module_get_module(entry);
        if (mod == nullptr) continue;
        if (const char* name = kmod_module_get_name(mod); name != nullptr && *name != '\0') {
            names.emplace_back(name);
        }
        kmod_module_unref(mod);
    }
    if (list != nullptr) kmod_module_unref_list(list);
    std::ranges::sort(names);
    names.erase(std::ranges::unique(names).begin(), names.end());
    return names;
}

}  // namespace devmgr::platform_linux
