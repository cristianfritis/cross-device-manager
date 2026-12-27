#include "devmgr/platform/linux/kmsg_reader.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <queue>
#include <string>
#include <string_view>

#include "devmgr/platform/linux/udev_field_mapping.hpp"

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

std::optional<std::string> readSubsystemName(const fs::path& dir) {
    std::error_code ec;
    const fs::path link = dir / "subsystem";
    if (!fs::is_symlink(link, ec)) return std::nullopt;
    const fs::path target = fs::read_symlink(link, ec);
    if (ec || target.empty()) return std::nullopt;
    const std::string name = target.filename().string();
    return name.empty() ? std::nullopt : std::optional<std::string>(name);
}

bool isEnumeratedSubsystem(std::string_view subsys) {
    return std::ranges::any_of(kSubsystems, [subsys](std::string_view s) { return s == subsys; });
}

std::string readUeventDevtype(const fs::path& dir) {
    std::ifstream in(dir / "uevent");
    if (!in.is_open()) return {};
    std::string line;
    while (std::getline(in, line)) {
        if (line.starts_with("DEVTYPE=")) {
            std::string val = line.substr(8);
            while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) val.pop_back();
            return val;
        }
    }
    return {};
}

bool isUsbDeviceNode(const fs::path& dir, std::string_view subsys) {
    if (subsys != "usb") return false;
    const std::string devtype = readUeventDevtype(dir);
    if (devtype == "usb_device") return true;
    if (devtype == "usb_interface") return false;
    std::error_code ec;
    return fs::is_regular_file(dir / "bDeviceClass", ec);
}

bool isUsbInterfaceNode(const fs::path& dir, std::string_view subsys) {
    if (subsys != "usb") return false;
    const std::string devtype = readUeventDevtype(dir);
    if (devtype == "usb_interface") return true;
    if (devtype == "usb_device") return false;
    std::error_code ec;
    return fs::is_regular_file(dir / "bInterfaceNumber", ec);
}

void collectNodeKeys(const fs::path& dir, const std::optional<std::string>& subsys,
                     std::unordered_set<std::string>& keys) {
    const std::string sysname = dir.filename().string();
    if (subsys && !sysname.empty()) {
        keys.insert("+" + *subsys + ":" + sysname);
    }
    if (const auto devVal = readFirstLine(dir / "dev"); devVal && !devVal->empty()) {
        const char prefix = (subsys && *subsys == "block") ? 'b' : 'c';
        keys.insert(std::string(1, prefix) + *devVal);
    }
    // Check net/<iface>/ifindex directly attached to this node.
    std::error_code ec;
    const fs::path netDir = dir / "net";
    if (fs::is_directory(netDir, ec) && !fs::is_symlink(netDir, ec)) {
        for (const auto& entry : fs::directory_iterator(netDir, ec)) {
            if (entry.is_symlink(ec) || !entry.is_directory(ec)) continue;
            if (const auto ifidx = readFirstLine(entry.path() / "ifindex");
                ifidx && !ifidx->empty()) {
                keys.insert("n" + *ifidx);
            }
        }
    }
}

core::Error mapOpenError(int err, const std::string& path) {
    if (err == EPERM || err == EACCES) {
        return {.code = core::Error::Code::Permission,
                .message = "cannot open " + path + ": " + std::strerror(err)};
    }
    if (err == ENOENT || err == ENXIO) {
        return {.code = core::Error::Code::Unsupported,
                .message = path + " is not available: " + std::strerror(err)};
    }
    return {.code = core::Error::Code::Io,
            .message = "cannot open " + path + ": " + std::strerror(err)};
}

}  // namespace

DeviceKeySetResult buildDeviceLogKeySet(const fs::path& devicePath, std::size_t maxDepth,
                                        std::size_t maxDirs) {
    DeviceKeySetResult out;
    std::error_code ec;
    if (!fs::is_directory(devicePath, ec)) return out;

    struct QueueItem {
        fs::path path;
        std::size_t depth = 0;
        bool parentIsUsbDevice = false;
    };
    std::queue<QueueItem> q;
    q.push({devicePath, 0, false});
    std::size_t visited = 0;

    while (!q.empty()) {
        const QueueItem item = std::move(q.front());
        q.pop();
        if (visited >= maxDirs) {
            out.truncated = true;
            break;
        }
        ++visited;

        const auto subsys = readSubsystemName(item.path);
        const bool isRoot = (item.depth == 0);
        if (!isRoot && subsys && isEnumeratedSubsystem(*subsys)) {
            // Stop rule (Part A.3): sibling/child enumerated device owns its
            // own log, EXCEPT a usb_device descends into its usb_interface children.
            if (!(item.parentIsUsbDevice && isUsbInterfaceNode(item.path, *subsys))) {
                continue;
            }
        }

        collectNodeKeys(item.path, subsys, out.keys);

        if (item.depth >= maxDepth) {
            // Check if there are child directories we would have descended into.
            for (const auto& child : fs::directory_iterator(item.path, ec)) {
                if (!child.is_symlink(ec) && child.is_directory(ec)) {
                    out.truncated = true;
                    break;
                }
            }
            continue;
        }

        const bool thisIsUsbDevice = subsys && isUsbDeviceNode(item.path, *subsys);
        for (const auto& child : fs::directory_iterator(item.path, ec)) {
            if (child.is_symlink(ec) || !child.is_directory(ec)) continue;
            const std::string name = child.path().filename().string();
            // Skip known non-device sysfs metadata directories for speed.
            if (name == "power" || name == "driver" || name == "subsystem" ||
                name == "firmware_node" || name == "iommu" || name == "iommu_group" ||
                name == "statistics" || name == "queues") {
                continue;
            }
            q.push({child.path(), item.depth + 1, thisIsUsbDevice});
        }
    }
    return out;
}

KmsgReader::KmsgReader(std::string kmsgPath, std::string sysfsRoot)
    : kmsgPath_(std::move(kmsgPath)), sysfsRoot_(std::move(sysfsRoot)) {}

core::Result<core::KernelLogReply> KmsgReader::readDeviceLogs(const std::string& nativeId,
                                                              const core::KernelLogQuery& query) {
    if (query.limit == 0U) {
        return core::makeError(core::Error::Code::InvalidArgs, "limit must be between 1 and 1000");
    }

    std::error_code ec;
    const fs::path devicePath = fs::weakly_canonical(fs::path(nativeId), ec);
    if (ec || !fs::is_directory(devicePath, ec)) {
        return core::makeError(core::Error::Code::NotFound, "device path not present: " + nativeId);
    }

    const int fd = ::open(kmsgPath_.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return tl::unexpected(mapOpenError(errno, kmsgPath_));

    struct FdGuard {
        int fd;
        ~FdGuard() {
            if (fd >= 0) ::close(fd);
        }
    } guard{fd};

    const DeviceKeySetResult keySet = buildDeviceLogKeySet(devicePath);
    core::KmsgScanAccumulator acc(query, keySet.keys);

    struct stat st{};
    const bool isRegularFile = (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
    if (isRegularFile) {
        // Fixture file mode (unit tests): records separated by blank lines or
        // starting a new header line (line not starting with ' ').
        std::string all;
        std::array<char, 8192> buf{};
        for (;;) {
            const ssize_t n = ::read(fd, buf.data(), buf.size());
            if (n < 0) {
                if (errno == EINTR) continue;
                return core::makeError(core::Error::Code::Io,
                                       "failed reading " + kmsgPath_ + ": " + std::strerror(errno));
            }
            if (n == 0) break;
            all.append(buf.data(), static_cast<std::size_t>(n));
        }
        std::string current;
        std::size_t pos = 0;
        while (pos < all.size()) {
            const std::size_t nl = all.find('\n', pos);
            const std::string_view line = nl == std::string::npos
                                              ? std::string_view(all).substr(pos)
                                              : std::string_view(all).substr(pos, nl - pos);
            const bool startsNewRecord = !line.empty() && line.front() != ' ';
            if (startsNewRecord && !current.empty()) {
                if (const auto rec = core::parseKmsgRecord(current)) acc.feedRecord(*rec);
                current.clear();
            }
            if (!line.empty()) {
                current.append(line);
                current.push_back('\n');
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        if (!current.empty()) {
            if (const auto rec = core::parseKmsgRecord(current)) acc.feedRecord(*rec);
        }
        return acc.finish(keySet.truncated);
    }

    // Real /dev/kmsg character device: each read() returns exactly one record
    // (header + continuation lines).
    std::array<char, 8192> buf{};
    for (;;) {
        const ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;  // caught up to tail
            if (errno == EPIPE) {
                // Ring buffer overwrote unread records: record loss and keep
                // reading from the oldest available record (Part A.4).
                acc.markPipeLost();
                continue;
            }
            return core::makeError(core::Error::Code::Io,
                                   "failed reading " + kmsgPath_ + ": " + std::strerror(errno));
        }
        if (n == 0) break;
        if (const auto rec =
                core::parseKmsgRecord(std::string_view(buf.data(), static_cast<std::size_t>(n)))) {
            acc.feedRecord(*rec);
        }
    }
    return acc.finish(keySet.truncated);
}

}  // namespace devmgr::platform_linux
