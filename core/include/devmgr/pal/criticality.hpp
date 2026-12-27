#pragma once
#include <string>
#include <vector>

#include "devmgr/core/result.hpp"

namespace devmgr::pal {

// Inputs to services::evaluateDisable. All entries are platform-native device
// identifiers in the same canonical form the enumerator produces, so they are
// prefix-comparable with a target device's nativeId. Gathered fresh per check —
// never cached.
struct CriticalityFacts {
    std::vector<std::string> rootBackingPaths;  // devices backing the / filesystem
    std::vector<std::string> bootBackingPaths;  // devices backing /boot (empty if none)
    std::vector<std::string>
        mountedStoragePaths;                      // devices backing other mounted block filesystems
    std::vector<std::string> keyboardPaths;       // live keyboard input devices
    std::vector<std::string> pointerPaths;        // live pointer input devices
    std::vector<std::string> activeNetworkPaths;  // hardware devices backing active (up) NICs
    // Non-empty when a critical backing source (such as / or /boot from a block
    // device) could not be resolved to sysfs; guards fail closed rather than
    // treating incomplete evidence as permission.
    std::vector<std::string> incompleteReasons;
};

// Platform contract that gathers CriticalityFacts. Linux impl:
// platform_linux::LinuxCriticalityProber. Injected into devmgrd
// (authoritative) and ApplicationFacade (advisory).
class ICriticalityProber {
   public:
    virtual ~ICriticalityProber() = default;
    virtual core::Result<CriticalityFacts> probe() = 0;
};

}  // namespace devmgr::pal
