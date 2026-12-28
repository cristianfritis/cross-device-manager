#include <gtest/gtest.h>

#include <cwchar>
#include <string>
#include <vector>

#include "devmgr/pal/backend_set.hpp"
#include "devmgr/pal/capabilities.hpp"
#include "devmgr/pal/platform_backends.hpp"
#include "devmgr/pal/refusing_backends.hpp"
#include "devmgr/platform/windows/windows_device_facts.hpp"
#include "devmgr/platform/windows/windows_device_mapper.hpp"
#include "fakes/backend_capability_invariant.hpp"
#include "platform/windows/src/cfgmgr_parent_reader.hpp"

// The Windows backend set, against the REAL factory. Built only where that
// factory is (DEVMGR_PLATFORM=windows), so this is the Windows CI job's test.
// Its neutral halves — the property mapper and the hotplug lifecycle — are
// covered on every platform by their own suites.
namespace {

using devmgr::pal::BackendOptions;
using devmgr::pal::PlatformBackends;
using devmgr::test::capabilityMismatches;

TEST(WindowsPlatformBackendsTest, CreatesWithoutAnEventBus) {
    // Nothing Windows implements publishes diagnostics on the bus, so an entry
    // point that has none still gets a fully wired set.
    const auto backends = PlatformBackends::create(BackendOptions{});
    ASSERT_TRUE(backends) << backends.error().message;
    ASSERT_NE(backends->get(), nullptr);
}

TEST(WindowsPlatformBackendsTest, ReportsExactlyTheThreeImplementedCapabilities) {
    const auto backends = PlatformBackends::create(BackendOptions{});
    ASSERT_TRUE(backends);
    const auto caps = (*backends)->capabilities();
    EXPECT_TRUE(caps.deviceEnumeration);
    EXPECT_TRUE(caps.hotplug);
    EXPECT_TRUE(caps.systemInfo);
    EXPECT_FALSE(caps.deviceControl);
    EXPECT_FALSE(caps.driverManagement);
    EXPECT_FALSE(caps.privilegedChannel);
    EXPECT_FALSE(caps.updateProviders);
    // Stated, not inferred from every device looking ordinary. A Windows write
    // verb may not ship until this is true.
    EXPECT_FALSE(caps.criticalityProbing);
    EXPECT_FALSE(caps.kernelLog);
}

// The descriptor and the set agree, which is what makes "no mutation is
// reachable" structural: the four mutating interfaces ARE the shared refusing
// instances, so there is no other object a call could land on.
TEST(WindowsPlatformBackendsTest, DescriptorAndSetAgree) {
    const auto backends = PlatformBackends::create(BackendOptions{});
    ASSERT_TRUE(backends);
    EXPECT_TRUE(capabilityMismatches((*backends)->capabilities(), (*backends)->backends()).empty());
    EXPECT_TRUE((*backends)->backends().updateProviders.empty());
}

TEST(WindowsPlatformBackendsTest, EveryMutatingVerbRefusesWithoutTouchingTheSystem) {
    const auto backends = PlatformBackends::create(BackendOptions{});
    ASSERT_TRUE(backends);
    const auto& set = (*backends)->backends();
    const devmgr::core::Device device;

    const auto refused = [](const auto& result) {
        return !result && result.error().code == devmgr::core::Error::Code::Unsupported;
    };

    EXPECT_TRUE(refused(set.controller.setEnabled("id", true, "")));
    EXPECT_TRUE(refused(set.controller.setEnabled("id", false, "")));
    EXPECT_TRUE(refused(set.controller.bindDriver("id", "driver")));
    EXPECT_TRUE(refused(set.controller.unbindDriver("id")));

    EXPECT_TRUE(refused(set.drivers.loadModule("mod")));
    EXPECT_TRUE(refused(set.drivers.unloadModule("mod")));
    EXPECT_TRUE(refused(set.drivers.driversFor(device)));
    EXPECT_TRUE(refused(set.drivers.listLoadedModules()));

    EXPECT_TRUE(refused(set.privileged.setDeviceEnabled(device, false)));
    EXPECT_TRUE(refused(set.privileged.loadModule("mod")));
    EXPECT_TRUE(refused(set.privileged.unloadModule("mod")));
    EXPECT_TRUE(refused(set.privileged.bindDriver(device, "driver")));
    EXPECT_TRUE(refused(set.privileged.unbindDriver(device)));
    EXPECT_TRUE(refused(set.privileged.snapshotCreate("label")));
    EXPECT_TRUE(refused(set.privileged.snapshotRestore("id")));
    EXPECT_TRUE(refused(set.privileged.snapshotDelete("id")));
    EXPECT_TRUE(refused(set.privileged.snapshotList()));
    EXPECT_TRUE(refused(set.privileged.snapshotDiff("base", "target")));
    EXPECT_TRUE(refused(set.privileged.listDisabledDevices()));
    EXPECT_TRUE(refused(set.privileged.readDeviceLogs("id", devmgr::core::KernelLogQuery{},
                                                      /*interactive=*/false)));

    EXPECT_TRUE(refused(set.criticality.probe()));
    EXPECT_TRUE(refused(set.kernelLog.readDeviceLogs("id", devmgr::core::KernelLogQuery{})));
}

// Secure Boot that cannot be read is unknown, never "off" — "off" is a claim
// that unsigned code loads.
TEST(WindowsPlatformBackendsTest, SystemInfoReportsWhatItCanVerify) {
    const auto backends = PlatformBackends::create(BackendOptions{});
    ASSERT_TRUE(backends);
    const auto info = (*backends)->backends().systemInfo.query();
    ASSERT_TRUE(info);
    EXPECT_FALSE(info->kernelVersion.empty());
    // Lockdown is a Linux concept; no Windows notion is substituted into it.
    EXPECT_EQ(info->lockdownMode, "none");
}

using devmgr::platform_windows::deviceIdFor;
using devmgr::platform_windows::DevnodeFacts;
using devmgr::platform_windows::kDnStarted;
using devmgr::platform_windows::detail::CfgMgrParentApi;
using devmgr::platform_windows::detail::EnumeratedDevnode;
using devmgr::platform_windows::detail::mapEnumeratedDevnodes;

constexpr DEVINST kChildDevInst = 101;
constexpr DEVINST kChildParentDevInst = 100;
constexpr DEVINST kSecondDevInst = 202;
constexpr DEVINST kSecondParentDevInst = 200;

constexpr const char* kChildInstanceId = R"(USB\VID_1234&PID_5678&MI_00\7&111&0&0000)";
constexpr const char* kChildParentInstanceId = R"(USB\VID_1234&PID_5678\6&222&0&1)";
constexpr const wchar_t* kChildParentWide = L"USB\\VID_1234&PID_5678\\6&222&0&1";

constexpr const char* kSecondInstanceId = R"(PCI\VEN_8086&DEV_A12F\3&11583659&0&A0)";
constexpr const char* kSecondParentInstanceId = R"(ACPI\PNP0A08\0)";
constexpr const wchar_t* kSecondParentWide = L"ACPI\\PNP0A08\\0";

std::vector<EnumeratedDevnode> twoEnumeratedRecords() {
    DevnodeFacts child;
    child.instanceId = kChildInstanceId;
    child.friendlyName = "Fixture HID Interface";
    child.manufacturer = "Example Corp";
    child.deviceClass = "HIDClass";
    child.service = "HidUsb";
    child.hardwareIds = {R"(USB\VID_1234&PID_5678&MI_00)"};
    child.status = kDnStarted;
    child.statusRead = true;

    DevnodeFacts second;
    second.instanceId = kSecondInstanceId;
    second.friendlyName = "USB Host Controller";
    second.service = "USBXHCI";
    second.status = kDnStarted;
    second.statusRead = true;

    return {
        EnumeratedDevnode{kChildDevInst, std::move(child)},
        EnumeratedDevnode{kSecondDevInst, std::move(second)},
    };
}

struct ChildCallCounts {
    int getParent = 0;
    int getSize = 0;
    int getId = 0;
};

void expectChildFieldsIntact(const devmgr::core::Device& child) {
    EXPECT_EQ(child.id, deviceIdFor(kChildInstanceId));
    EXPECT_EQ(child.bus, devmgr::core::BusType::Usb);
    EXPECT_EQ(child.nativeId, kChildInstanceId);
    EXPECT_EQ(child.name, "Fixture HID Interface");
    ASSERT_TRUE(child.boundDriver.has_value());
    EXPECT_EQ(*child.boundDriver, "HidUsb");
    EXPECT_EQ(child.status, devmgr::core::DeviceStatus::Active);
}

void expectSecondDeviceIntact(const devmgr::core::Device& second) {
    EXPECT_EQ(second.id, deviceIdFor(kSecondInstanceId));
    EXPECT_EQ(second.bus, devmgr::core::BusType::Pci);
    EXPECT_EQ(second.nativeId, kSecondInstanceId);
    EXPECT_EQ(second.name, "USB Host Controller");
    ASSERT_TRUE(second.boundDriver.has_value());
    EXPECT_EQ(*second.boundDriver, "USBXHCI");
    EXPECT_EQ(second.status, devmgr::core::DeviceStatus::Active);
    ASSERT_TRUE(second.parent.has_value());
    EXPECT_EQ(*second.parent, deviceIdFor(kSecondParentInstanceId));
}

CONFIGRET copyWideString(PWSTR buffer, ULONG bufferLen, const wchar_t* text) {
    const std::size_t len = std::wcslen(text);
    if (bufferLen < len + 1) return CR_BUFFER_SMALL;
    std::wmemcpy(buffer, text, len + 1);
    return CR_SUCCESS;
}

CfgMgrParentApi makeTwoDeviceParentApi(ChildCallCounts& childCounts) {
    return CfgMgrParentApi{
        [&](PDEVINST outParent, DEVINST devInst, ULONG) -> CONFIGRET {
            if (devInst == kChildDevInst) {
                ++childCounts.getParent;
                *outParent = kChildParentDevInst;
                return CR_SUCCESS;
            }
            if (devInst == kSecondDevInst) {
                *outParent = kSecondParentDevInst;
                return CR_SUCCESS;
            }
            return CR_NO_SUCH_DEVNODE;
        },
        [&](PULONG outLen, DEVINST devInst, ULONG) -> CONFIGRET {
            if (devInst == kChildParentDevInst) {
                ++childCounts.getSize;
                *outLen = static_cast<ULONG>(std::wcslen(kChildParentWide));
                return CR_SUCCESS;
            }
            if (devInst == kSecondParentDevInst) {
                *outLen = static_cast<ULONG>(std::wcslen(kSecondParentWide));
                return CR_SUCCESS;
            }
            return CR_NO_SUCH_DEVNODE;
        },
        [&](DEVINST devInst, PWSTR buffer, ULONG bufferLen, ULONG) -> CONFIGRET {
            if (devInst == kChildParentDevInst) {
                ++childCounts.getId;
                return copyWideString(buffer, bufferLen, kChildParentWide);
            }
            if (devInst == kSecondParentDevInst) {
                return copyWideString(buffer, bufferLen, kSecondParentWide);
            }
            return CR_NO_SUCH_DEVNODE;
        },
    };
}

TEST(WindowsParentRead, SuccessPopulatesParentIdForEveryEnumeratedDevice) {
    ChildCallCounts counts;
    const auto api = makeTwoDeviceParentApi(counts);

    const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

    ASSERT_EQ(devices.size(), 2U);
    expectChildFieldsIntact(devices[0]);
    ASSERT_TRUE(devices[0].parent.has_value());
    EXPECT_EQ(*devices[0].parent, deviceIdFor(kChildParentInstanceId));
    expectSecondDeviceIntact(devices[1]);
    EXPECT_EQ(counts.getParent, 1);
    EXPECT_EQ(counts.getSize, 1);
    EXPECT_EQ(counts.getId, 1);
}

TEST(WindowsParentRead, ParentLookupFailureLeavesParentUnsetAndStopsImmediately) {
    ChildCallCounts counts;
    auto api = makeTwoDeviceParentApi(counts);
    const auto baseGetParent = api.getParent;
    api.getParent = [&](PDEVINST outParent, DEVINST devInst, ULONG flags) -> CONFIGRET {
        if (devInst == kChildDevInst) {
            ++counts.getParent;
            return CR_NO_SUCH_DEVNODE;
        }
        return baseGetParent(outParent, devInst, flags);
    };

    const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

    ASSERT_EQ(devices.size(), 2U);
    expectChildFieldsIntact(devices[0]);
    EXPECT_FALSE(devices[0].parent.has_value());
    expectSecondDeviceIntact(devices[1]);
    EXPECT_EQ(counts.getParent, 1);
    EXPECT_EQ(counts.getSize, 0);
    EXPECT_EQ(counts.getId, 0);
}

TEST(WindowsParentRead, SizeLookupFailureLeavesParentUnsetAndStopsImmediately) {
    ChildCallCounts counts;
    auto api = makeTwoDeviceParentApi(counts);
    const auto baseGetSize = api.getDeviceIdSize;
    api.getDeviceIdSize = [&](PULONG outLen, DEVINST devInst, ULONG flags) -> CONFIGRET {
        if (devInst == kChildParentDevInst) {
            ++counts.getSize;
            return CR_FAILURE;
        }
        return baseGetSize(outLen, devInst, flags);
    };

    const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

    ASSERT_EQ(devices.size(), 2U);
    expectChildFieldsIntact(devices[0]);
    EXPECT_FALSE(devices[0].parent.has_value());
    expectSecondDeviceIntact(devices[1]);
    EXPECT_EQ(counts.getParent, 1);
    EXPECT_EQ(counts.getSize, 1);
    EXPECT_EQ(counts.getId, 0);
}

TEST(WindowsParentRead, ZeroAndOverLimitSizesLeaveParentUnsetAndStopAtSizeStep) {
    for (const ULONG badSize : {ULONG{0}, static_cast<ULONG>(MAX_DEVICE_ID_LEN),
                                static_cast<ULONG>(MAX_DEVICE_ID_LEN + 32)}) {
        SCOPED_TRACE(badSize);
        ChildCallCounts counts;
        auto api = makeTwoDeviceParentApi(counts);
        const auto baseGetSize = api.getDeviceIdSize;
        api.getDeviceIdSize = [&](PULONG outLen, DEVINST devInst, ULONG flags) -> CONFIGRET {
            if (devInst == kChildParentDevInst) {
                ++counts.getSize;
                *outLen = badSize;
                return CR_SUCCESS;
            }
            return baseGetSize(outLen, devInst, flags);
        };

        const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

        ASSERT_EQ(devices.size(), 2U);
        expectChildFieldsIntact(devices[0]);
        EXPECT_FALSE(devices[0].parent.has_value());
        expectSecondDeviceIntact(devices[1]);
        EXPECT_EQ(counts.getParent, 1);
        EXPECT_EQ(counts.getSize, 1);
        EXPECT_EQ(counts.getId, 0);
    }
}

TEST(WindowsParentRead, ReadErrorAndBufferSmallLeaveParentUnsetWithoutRetrying) {
    for (const CONFIGRET badResult : {CONFIGRET{CR_FAILURE}, CONFIGRET{CR_BUFFER_SMALL}}) {
        SCOPED_TRACE(badResult);
        ChildCallCounts counts;
        auto api = makeTwoDeviceParentApi(counts);
        const auto baseGetId = api.getDeviceId;
        api.getDeviceId = [&](DEVINST devInst, PWSTR buffer, ULONG bufferLen,
                              ULONG flags) -> CONFIGRET {
            if (devInst == kChildParentDevInst) {
                ++counts.getId;
                return badResult;
            }
            return baseGetId(devInst, buffer, bufferLen, flags);
        };

        const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

        ASSERT_EQ(devices.size(), 2U);
        expectChildFieldsIntact(devices[0]);
        EXPECT_FALSE(devices[0].parent.has_value());
        expectSecondDeviceIntact(devices[1]);
        EXPECT_EQ(counts.getParent, 1);
        EXPECT_EQ(counts.getSize, 1);
        EXPECT_EQ(counts.getId, 1);
    }
}

TEST(WindowsParentRead, EmptyAndUnterminatedBuffersLeaveParentUnset) {
    enum class BadBuffer { Empty, AllNonNul, Untouched };
    for (const BadBuffer mode : {BadBuffer::Empty, BadBuffer::AllNonNul, BadBuffer::Untouched}) {
        SCOPED_TRACE(static_cast<int>(mode));
        ChildCallCounts counts;
        auto api = makeTwoDeviceParentApi(counts);
        const auto baseGetId = api.getDeviceId;
        api.getDeviceId = [&](DEVINST devInst, PWSTR buffer, ULONG bufferLen,
                              ULONG flags) -> CONFIGRET {
            if (devInst == kChildParentDevInst) {
                ++counts.getId;
                if (mode == BadBuffer::Empty && bufferLen > 0) {
                    buffer[0] = L'\0';
                } else if (mode == BadBuffer::AllNonNul) {
                    std::wmemset(buffer, L'A', bufferLen);
                }
                return CR_SUCCESS;
            }
            return baseGetId(devInst, buffer, bufferLen, flags);
        };

        const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

        ASSERT_EQ(devices.size(), 2U);
        expectChildFieldsIntact(devices[0]);
        EXPECT_FALSE(devices[0].parent.has_value());
        expectSecondDeviceIntact(devices[1]);
        EXPECT_EQ(counts.getParent, 1);
        EXPECT_EQ(counts.getSize, 1);
        EXPECT_EQ(counts.getId, 1);
    }
}

TEST(WindowsParentRead, InvalidUtf16SurrogateLeavesParentUnset) {
    ChildCallCounts counts;
    auto api = makeTwoDeviceParentApi(counts);
    const auto baseGetSize = api.getDeviceIdSize;
    const auto baseGetId = api.getDeviceId;
    api.getDeviceIdSize = [&](PULONG outLen, DEVINST devInst, ULONG flags) -> CONFIGRET {
        if (devInst == kChildParentDevInst) {
            ++counts.getSize;
            *outLen = 4;
            return CR_SUCCESS;
        }
        return baseGetSize(outLen, devInst, flags);
    };
    api.getDeviceId = [&](DEVINST devInst, PWSTR buffer, ULONG bufferLen,
                          ULONG flags) -> CONFIGRET {
        if (devInst == kChildParentDevInst) {
            ++counts.getId;
            if (bufferLen < 5) return CR_BUFFER_SMALL;
            buffer[0] = L'U';
            buffer[1] = L'S';
            buffer[2] = L'B';
            buffer[3] = static_cast<wchar_t>(0xD800);  // lone high surrogate
            buffer[4] = L'\0';
            return CR_SUCCESS;
        }
        return baseGetId(devInst, buffer, bufferLen, flags);
    };

    const auto devices = mapEnumeratedDevnodes(twoEnumeratedRecords(), api);

    ASSERT_EQ(devices.size(), 2U);
    expectChildFieldsIntact(devices[0]);
    EXPECT_FALSE(devices[0].parent.has_value());
    expectSecondDeviceIntact(devices[1]);
    EXPECT_EQ(counts.getParent, 1);
    EXPECT_EQ(counts.getSize, 1);
    EXPECT_EQ(counts.getId, 1);
}

}  // namespace
