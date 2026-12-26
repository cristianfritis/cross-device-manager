#pragma once

// clang-format off
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "devmgr/core/device.hpp"
#include "devmgr/platform/windows/windows_device_facts.hpp"
#include "devmgr/platform/windows/windows_device_mapper.hpp"
#include "windows_text.hpp"

// Internal to platform/windows — backend-private three-call Configuration
// Manager parent reader seam. Confines CM_Get_Parent / CM_Get_Device_ID_Size /
// CM_Get_Device_IDW so production enumeration and Windows-only native failure
// tests share the exact same per-device parent/read/map/append path.
namespace devmgr::platform_windows::detail {

struct CfgMgrParentApi {
    std::function<CONFIGRET(PDEVINST, DEVINST, ULONG)> getParent;
    std::function<CONFIGRET(PULONG, DEVINST, ULONG)> getDeviceIdSize;
    std::function<CONFIGRET(DEVINST, PWSTR, ULONG, ULONG)> getDeviceId;
};

struct EnumeratedDevnode {
    DEVINST devInst = 0;
    DevnodeFacts facts;
};

inline CfgMgrParentApi liveCfgMgrParentApi() {
    return CfgMgrParentApi{
        [](PDEVINST outParent, DEVINST devInst, ULONG flags) {
            return ::CM_Get_Parent(outParent, devInst, flags);
        },
        [](PULONG outLen, DEVINST devInst, ULONG flags) {
            return ::CM_Get_Device_ID_Size(outLen, devInst, flags);
        },
        [](DEVINST devInst, PWSTR buffer, ULONG bufferLen, ULONG flags) {
            return ::CM_Get_Device_IDW(devInst, buffer, bufferLen, flags);
        },
    };
}

// Best-effort read of one direct parent instance identifier.
// Stops immediately on the first failing step without retries; any failure,
// out-of-bounds size, missing NUL terminator, empty string, or ill-formed
// UTF-16 returns an empty string so the device stays intact with parent unset.
inline std::string readParentInstanceId(DEVINST devInst, const CfgMgrParentApi& api) {
    if (!api.getParent || !api.getDeviceIdSize || !api.getDeviceId) return {};

    DEVINST parentDevInst = 0;
    if (api.getParent(&parentDevInst, devInst, 0) != CR_SUCCESS) return {};

    ULONG charsExcludingNul = 0;
    if (api.getDeviceIdSize(&charsExcludingNul, parentDevInst, 0) != CR_SUCCESS) return {};

    // CM_Get_Device_ID_Size returns the length excluding the terminating NUL,
    // while MAX_DEVICE_ID_LEN includes the NUL terminator.
    if (charsExcludingNul == 0 || charsExcludingNul >= MAX_DEVICE_ID_LEN) return {};

    const ULONG bufferLen = charsExcludingNul + 1;
    std::vector<wchar_t> buffer(static_cast<std::size_t>(bufferLen), L'X');
    if (api.getDeviceId(parentDevInst, buffer.data(), bufferLen, 0) != CR_SUCCESS) return {};

    const auto nulIt = std::find(buffer.begin(), buffer.end(), L'\0');
    if (nulIt == buffer.end()) return {};

    const std::size_t actualChars = static_cast<std::size_t>(nulIt - buffer.begin());
    if (actualChars == 0) return {};

    return toUtf8Strict(buffer.data(), static_cast<int>(actualChars));
}

inline DevnodeFacts populateParentAndFinalize(DEVINST devInst, DevnodeFacts facts,
                                              const CfgMgrParentApi& api) {
    facts.parentInstanceId = readParentInstanceId(devInst, api);
    return facts;
}

inline void appendMappedDevnode(std::vector<core::Device>& out, DEVINST devInst, DevnodeFacts facts,
                                const CfgMgrParentApi& api) {
    out.push_back(mapDevice(populateParentAndFinalize(devInst, std::move(facts), api)));
}

inline std::vector<core::Device> mapEnumeratedDevnodes(
    const std::vector<EnumeratedDevnode>& records, const CfgMgrParentApi& api) {
    std::vector<core::Device> out;
    out.reserve(records.size());
    for (const auto& record : records) {
        appendMappedDevnode(out, record.devInst, record.facts, api);
    }
    return out;
}

}  // namespace devmgr::platform_windows::detail
