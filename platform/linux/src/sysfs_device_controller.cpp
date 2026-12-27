#include "devmgr/platform/linux/sysfs_device_controller.hpp"

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace devmgr::platform_linux {
namespace fs = std::filesystem;

namespace {
// Canonical containment: `path` must resolve to a directory at or below
// `root`. Rejects symlink/".." escapes — the daemon trusts nothing from the
// client (spec: validate before guard/auth/act).
bool isContained(const fs::path& canonicalPath, const fs::path& canonicalRoot) {
    const auto rel = canonicalPath.lexically_relative(canonicalRoot);
    return !rel.empty() && !rel.native().starts_with("..");
}

std::string trimAscii(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\n' ||
                             text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\n' ||
                             text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

core::Result<void> writeAttr(const fs::path& attr, const std::string& value) {
    std::ofstream out(attr);
    if (!out)
        return core::makeError(core::Error::Code::Io, "cannot open " + attr.string() + ": " +
                                                          std::generic_category().message(errno));
    out << value;
    out.flush();
    if (!out) return core::makeError(core::Error::Code::Io, "write failed: " + attr.string());
    return {};
}

core::Result<std::string> readAttrTrimmed(const fs::path& attr) {
    errno = 0;
    std::ifstream in(attr);
    if (!in) {
        const int err = errno;
        if (err == ENOENT || err == ENODEV) {
            return core::makeError(core::Error::Code::NotFound,
                                   "device disconnected while reading " + attr.string());
        }
        return core::makeError(core::Error::Code::Io, "cannot read " + attr.string() + ": " +
                                                          std::generic_category().message(err));
    }
    std::string line;
    std::getline(in, line);
    if (in.bad()) {
        return core::makeError(core::Error::Code::Io,
                               "read failed while verifying " + attr.string());
    }
    return trimAscii(line);
}

bool devicePresent(const fs::path& device) {
    std::error_code ec;
    return fs::is_directory(device, ec);
}

template <typename CheckFn>
bool waitForConvergence(const SysfsControllerOptions& opts, CheckFn&& check) {
    if (check()) return true;
    const auto deadline = std::chrono::steady_clock::now() + opts.verifyTimeout;
    const auto step = opts.verifyPollInterval.count() > 0 ? opts.verifyPollInterval
                                                          : std::chrono::milliseconds{1};
    while (std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(step);
        if (check()) return true;
    }
    return false;
}

// <dev>/subsystem -> <root>/bus/<bus>; returns the bus directory.
core::Result<fs::path> busDirFor(const fs::path& device) {
    std::error_code ec;
    fs::path bus = fs::weakly_canonical(device / "subsystem", ec);
    if (ec || !fs::is_directory(bus, ec))
        return core::makeError(core::Error::Code::Unsupported,
                               "no subsystem link at " + device.string());
    return bus;
}

std::optional<std::string> boundDriverName(const fs::path& device) {
    std::error_code ec;
    const fs::path link = device / "driver";
    if (!fs::is_symlink(link, ec)) return std::nullopt;
    const fs::path target = fs::read_symlink(link, ec);
    if (ec) return std::nullopt;
    return target.filename().string();
}

core::Result<void> verifyAuthorizedState(const fs::path& device, const fs::path& authorized,
                                         const std::string& expected,
                                         const SysfsControllerOptions& opts) {
    std::string observed;
    std::optional<core::Error> terminalError;
    const bool converged = waitForConvergence(opts, [&]() {
        if (!devicePresent(device)) {
            terminalError =
                core::Error{core::Error::Code::NotFound,
                            "device disconnected during authorized update: " + device.string()};
            return true;
        }
        auto readBack = readAttrTrimmed(authorized);
        if (!readBack) {
            terminalError = readBack.error();
            return true;
        }
        observed = std::move(*readBack);
        return observed == expected;
    });
    if (terminalError) return tl::unexpected(*terminalError);
    if (!converged) {
        return core::makeError(core::Error::Code::Io,
                               "authorized write succeeded, but observed state is '" + observed +
                                   "' instead of '" + expected + "' at " + authorized.string());
    }
    return {};
}

core::Result<void> verifyUnbound(const fs::path& device, const SysfsControllerOptions& opts) {
    if (!opts.verifyDriverState) return {};
    std::optional<std::string> observed;
    bool disconnected = false;
    const bool converged = waitForConvergence(opts, [&]() {
        if (!devicePresent(device)) {
            disconnected = true;
            return true;
        }
        observed = boundDriverName(device);
        return !observed.has_value();
    });
    if (disconnected) {
        return core::makeError(core::Error::Code::NotFound,
                               "device disconnected during driver unbind: " + device.string());
    }
    if (!converged) {
        return core::makeError(core::Error::Code::Io,
                               "driver unbind write succeeded, but device is still bound to '" +
                                   observed.value_or("unknown") + "' at " + device.string());
    }
    return {};
}

core::Result<void> verifyBound(const fs::path& device, const std::optional<std::string>& expected,
                               const char* actionLabel, const SysfsControllerOptions& opts) {
    if (!opts.verifyDriverState) return {};
    std::optional<std::string> observed;
    bool disconnected = false;
    const bool converged = waitForConvergence(opts, [&]() {
        if (!devicePresent(device)) {
            disconnected = true;
            return true;
        }
        observed = boundDriverName(device);
        if (!observed.has_value()) return false;
        return !expected.has_value() || *observed == *expected;
    });
    if (disconnected) {
        return core::makeError(
            core::Error::Code::NotFound,
            std::string("device disconnected during ") + actionLabel + ": " + device.string());
    }
    if (!converged) {
        if (expected) {
            return core::makeError(core::Error::Code::Io,
                                   std::string(actionLabel) +
                                       " write succeeded, but device is bound to '" +
                                       observed.value_or("none") + "' instead of '" + *expected +
                                       "' at " + device.string());
        }
        return core::makeError(core::Error::Code::Io,
                               std::string(actionLabel) +
                                   " write succeeded, but no driver bound to " + device.string());
    }
    return {};
}

// Mechanism 1 (Phase 4, USB): the authorized attribute.
core::Result<std::optional<std::string>> viaAuthorized(const fs::path& device,
                                                       const fs::path& authorized, bool enabled,
                                                       const SysfsControllerOptions& opts) {
    const std::string expected = enabled ? "1" : "0";
    auto w = writeAttr(authorized, expected);
    if (!w) return tl::unexpected(w.error());
    auto verified = verifyAuthorizedState(device, authorized, expected, opts);
    if (!verified) return tl::unexpected(verified.error());
    return std::optional<std::string>{};  // nullopt => authorized mechanism
}

// Mechanism 2 disable (spec §5.4): unbind the currently bound driver.
core::Result<std::optional<std::string>> disableViaUnbind(const fs::path& device,
                                                          const fs::path& bus,
                                                          const SysfsControllerOptions& opts) {
    auto driver = boundDriverName(device);
    if (!driver) return std::optional<std::string>{""};  // nothing bound: no-op disable
    auto w = writeAttr(bus / "drivers" / *driver / "unbind", device.filename().string());
    if (!w) return tl::unexpected(w.error());
    auto verified = verifyUnbound(device, opts);
    if (!verified) return tl::unexpected(verified.error());
    return driver;
}

// Mechanism 2 enable (spec §5.4): driver_override (when hinted and supported)
// -> drivers_probe -> ALWAYS clear the override, success or failure (never sticky).
core::Result<std::optional<std::string>> enableViaProbe(const fs::path& device, const fs::path& bus,
                                                        const std::string& rebindDriverHint,
                                                        const SysfsControllerOptions& opts) {
    std::error_code ec;
    const fs::path override = device / "driver_override";
    const bool useOverride = !rebindDriverHint.empty() && fs::exists(override, ec);
    if (useOverride) {
        auto w = writeAttr(override, rebindDriverHint);
        if (!w) return tl::unexpected(w.error());
    }
    auto probe = writeAttr(bus / "drivers_probe", device.filename().string());
    if (useOverride) {
        auto clear = writeAttr(override, "");  // scope-guard semantics
        if (probe && !clear) return tl::unexpected(clear.error());
    }
    if (!probe) return tl::unexpected(probe.error());
    auto verified = verifyBound(device, std::nullopt, "drivers_probe", opts);
    if (!verified) return tl::unexpected(verified.error());
    return std::optional<std::string>{};
}
}  // namespace

SysfsDeviceController::SysfsDeviceController(std::string sysfsRoot, SysfsControllerOptions options)
    : sysfsRoot_(std::move(sysfsRoot)), options_(options) {}

core::Result<fs::path> SysfsDeviceController::canonicalDevice(const std::string& sysfsPath) const {
    std::error_code ec;
    fs::path canonical = fs::weakly_canonical(fs::path(sysfsPath), ec);
    if (ec) return core::makeError(core::Error::Code::NotFound, "cannot resolve " + sysfsPath);
    const fs::path root = fs::weakly_canonical(fs::path(sysfsRoot_), ec);
    if (ec || !isContained(canonical, root))
        return core::makeError(core::Error::Code::NotFound,
                               "path outside sysfs root: " + sysfsPath);
    if (!fs::is_directory(canonical, ec))
        return core::makeError(core::Error::Code::NotFound,
                               "device no longer present: " + sysfsPath);
    return canonical;
}

core::Result<std::optional<std::string>> SysfsDeviceController::setEnabled(
    const std::string& sysfsPath, bool enabled, const std::string& rebindDriverHint) {
    auto device = canonicalDevice(sysfsPath);
    if (!device) return tl::unexpected(device.error());
    std::error_code ec;

    const fs::path authorized = *device / "authorized";
    if (fs::exists(authorized, ec)) return viaAuthorized(*device, authorized, enabled, options_);

    auto bus = busDirFor(*device);
    if (!bus) return tl::unexpected(bus.error());

    if (!enabled) return disableViaUnbind(*device, *bus, options_);
    return enableViaProbe(*device, *bus, rebindDriverHint, options_);
}

core::Result<void> SysfsDeviceController::unbindDriver(const std::string& sysfsPath) {
    auto device = canonicalDevice(sysfsPath);
    if (!device) return tl::unexpected(device.error());
    const auto driver = boundDriverName(*device);
    if (!driver)
        return core::makeError(core::Error::Code::NotFound,
                               "no driver bound at " + device->string());
    auto bus = busDirFor(*device);
    if (!bus) return tl::unexpected(bus.error());
    auto w = writeAttr(*bus / "drivers" / *driver / "unbind", device->filename().string());
    if (!w) return w;
    return verifyUnbound(*device, options_);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — IDeviceController signature
core::Result<void> SysfsDeviceController::bindDriver(const std::string& sysfsPath,
                                                     const std::string& driverName) {
    auto device = canonicalDevice(sysfsPath);
    if (!device) return tl::unexpected(device.error());
    auto bus = busDirFor(*device);
    if (!bus) return tl::unexpected(bus.error());
    std::error_code ec;
    const fs::path bindAttr = *bus / "drivers" / driverName / "bind";
    if (!fs::exists(bindAttr, ec))
        return core::makeError(core::Error::Code::NotFound,
                               "no such driver on this bus: " + driverName);
    auto w = writeAttr(bindAttr, device->filename().string());
    if (!w) return w;
    return verifyBound(*device, driverName, "driver bind", options_);
}

}  // namespace devmgr::platform_linux
