#pragma once
#include <cstddef>
#include <filesystem>
#include <string>
#include <unordered_set>

#include "devmgr/core/kernel_log.hpp"
#include "devmgr/core/result.hpp"
#include "devmgr/pal/interfaces.hpp"

namespace devmgr::platform_linux {

inline constexpr std::size_t kDefaultKeySetMaxDepth = 16;
inline constexpr std::size_t kDefaultKeySetMaxDirs = 4096;

struct DeviceKeySetResult {
    std::unordered_set<std::string> keys;
    bool truncated = false;
};

// Walks a device's sysfs subtree without following symlinks to build the exact
// set of kernel log `DEVICE=` keys belonging to this device and its child
// nodes (`+<subsys>:<name>`, `n<ifindex>`, `b<maj>:<min>`, `c<maj>:<min>`).
// Stops at enumerated sibling-subsystem boundaries (`pci`, `usb`, `platform`,
// `virtio`) except that a `usb_device` descends into its `usb_interface`
// children (Part A.3).
DeviceKeySetResult buildDeviceLogKeySet(const std::filesystem::path& devicePath,
                                        std::size_t maxDepth = kDefaultKeySetMaxDepth,
                                        std::size_t maxDirs = kDefaultKeySetMaxDirs);

// Reads `/dev/kmsg` (or a fixture file/pipe in tests) filtered to the exact
// key set of one device. Shared by both the direct unprivileged client path
// and `devmgrd`'s `RequestProcessor::readDeviceLogs`.
class KmsgReader final : public pal::IKernelLog {
   public:
    explicit KmsgReader(std::string kmsgPath = "/dev/kmsg", std::string sysfsRoot = "/sys");

    core::Result<core::KernelLogReply> readDeviceLogs(const std::string& nativeId,
                                                      const core::KernelLogQuery& query) override;

   private:
    std::string kmsgPath_;
    std::string sysfsRoot_;
};

}  // namespace devmgr::platform_linux
