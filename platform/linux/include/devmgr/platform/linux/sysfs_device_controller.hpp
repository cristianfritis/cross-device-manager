#pragma once
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>

#include "devmgr/pal/interfaces.hpp"

namespace devmgr::platform_linux {

struct SysfsControllerOptions {
    // Verify that the device's `driver` symlink converges after bind/unbind/probe
    // writes. Always enabled in production; unit tests using static regular files
    // for write-only sysfs attributes may disable it to test write formatting.
    bool verifyDriverState = true;
    std::chrono::milliseconds verifyTimeout{200};
    std::chrono::milliseconds verifyPollInterval{10};
};

// Acts on canonical sysfs paths under an injectable root (tests use tmp trees).
// Mechanism selection is attribute-driven: `authorized` present => USB
// authorized mechanism; otherwise driver unbind + driver_override/drivers_probe
// rebind (spec §5.4). Every action verifies observed post-write sysfs state
// instead of treating a successful write as convergence.
class SysfsDeviceController final : public pal::IDeviceController {
   public:
    explicit SysfsDeviceController(std::string sysfsRoot = "/sys",
                                   SysfsControllerOptions options = {});
    core::Result<std::optional<std::string>> setEnabled(
        const std::string& sysfsPath, bool enabled, const std::string& rebindDriverHint) override;
    core::Result<void> bindDriver(const std::string& sysfsPath,
                                  const std::string& driverName) override;
    core::Result<void> unbindDriver(const std::string& sysfsPath) override;

   private:
    [[nodiscard]] core::Result<std::filesystem::path> canonicalDevice(
        const std::string& sysfsPath) const;
    std::string sysfsRoot_;
    SysfsControllerOptions options_;
};

}  // namespace devmgr::platform_linux
