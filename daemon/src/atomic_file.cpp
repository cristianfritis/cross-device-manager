#include "devmgr/daemon/atomic_file.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <optional>
#include <system_error>
#include <utility>

namespace devmgr::daemon {
namespace fs = std::filesystem;

namespace {

constexpr std::size_t kReadChunkSize = 8192;
constexpr mode_t kTmpFileMode = 0644;
constexpr std::uint8_t kAsciiMax = 0x7FU;
constexpr std::uint8_t kContMin = 0x80U;
constexpr std::uint8_t kContMax = 0xBFU;
constexpr std::uint8_t kLead2Min = 0xC2U;
constexpr std::uint8_t kLead2Max = 0xDFU;
constexpr std::uint8_t kLead3E0 = 0xE0U;
constexpr std::uint8_t kLead3E0SecondMin = 0xA0U;
constexpr std::uint8_t kLead3Ed = 0xEDU;
constexpr std::uint8_t kLead3EdSecondMax = 0x9FU;
constexpr std::uint8_t kLead3Max = 0xEFU;
constexpr std::uint8_t kLead4F0 = 0xF0U;
constexpr std::uint8_t kLead4F0SecondMin = 0x90U;
constexpr std::uint8_t kLead4F4 = 0xF4U;
constexpr std::uint8_t kLead4F4SecondMax = 0x8FU;
constexpr unsigned int kNibbleShift = 4U;
constexpr unsigned int kLowNibbleMask = 0x0FU;

class ScopedFd {
   public:
    ScopedFd() = default;
    explicit ScopedFd(int fd) : fd_(fd) {}
    ~ScopedFd() {
        if (fd_ >= 0) ::close(fd_);
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0) ::close(fd_);
            fd_ = std::exchange(other.fd_, -1);
        }
        return *this;
    }

    [[nodiscard]] int get() const { return fd_; }
    [[nodiscard]] bool valid() const { return fd_ >= 0; }
    int close() {
        if (fd_ < 0) return 0;
        return ::close(std::exchange(fd_, -1));
    }

   private:
    int fd_ = -1;
};

class ScopedDir {
   public:
    explicit ScopedDir(DIR* dir) : dir_(dir) {}
    ~ScopedDir() {
        if (dir_ != nullptr) ::closedir(dir_);
    }
    ScopedDir(const ScopedDir&) = delete;
    ScopedDir& operator=(const ScopedDir&) = delete;
    ScopedDir(ScopedDir&&) = delete;
    ScopedDir& operator=(ScopedDir&&) = delete;

    [[nodiscard]] DIR* get() const { return dir_; }

   private:
    DIR* dir_ = nullptr;
};

std::string errnoMessage(int err) {
    return std::error_code(err, std::generic_category()).message();
}

bool isCont(std::uint8_t byte) {
    return byte >= kContMin && byte <= kContMax;
}

std::uint8_t byteAt(std::string_view text, std::size_t pos) {
    return static_cast<std::uint8_t>(static_cast<unsigned char>(text[pos]));
}

std::size_t utf8ThreeByteLength(std::string_view text, std::size_t pos) {
    if (pos + 2 >= text.size()) return 0;
    const std::uint8_t b0 = byteAt(text, pos);
    const std::uint8_t b1 = byteAt(text, pos + 1);
    const std::uint8_t b2 = byteAt(text, pos + 2);
    if (!isCont(b2)) return 0;
    if (b0 == kLead3E0) return (b1 >= kLead3E0SecondMin && b1 <= kContMax) ? 3 : 0;
    if (b0 == kLead3Ed) return (b1 >= kContMin && b1 <= kLead3EdSecondMax) ? 3 : 0;
    return isCont(b1) ? 3 : 0;
}

std::size_t utf8FourByteLength(std::string_view text, std::size_t pos) {
    if (pos + 3 >= text.size()) return 0;
    const std::uint8_t b0 = byteAt(text, pos);
    const std::uint8_t b1 = byteAt(text, pos + 1);
    const std::uint8_t b2 = byteAt(text, pos + 2);
    const std::uint8_t b3 = byteAt(text, pos + 3);
    if (!isCont(b2) || !isCont(b3)) return 0;
    if (b0 == kLead4F0) return (b1 >= kLead4F0SecondMin && b1 <= kContMax) ? 4 : 0;
    if (b0 == kLead4F4) return (b1 >= kContMin && b1 <= kLead4F4SecondMax) ? 4 : 0;
    return isCont(b1) ? 4 : 0;
}

std::size_t utf8SequenceLength(std::string_view text, std::size_t pos) {
    const std::uint8_t b0 = byteAt(text, pos);
    if (b0 <= kAsciiMax) return 1;
    if (b0 >= kLead2Min && b0 <= kLead2Max) {
        return (pos + 1 < text.size() && isCont(byteAt(text, pos + 1))) ? 2 : 0;
    }
    if (b0 >= kLead3E0 && b0 <= kLead3Max) return utf8ThreeByteLength(text, pos);
    if (b0 >= kLead4F0 && b0 <= kLead4F4) return utf8FourByteLength(text, pos);
    return 0;
}

std::string tooLargeDetail(std::size_t size, std::size_t maxBytes) {
    return "is " + std::to_string(size) + " bytes; limit " + std::to_string(maxBytes);
}

struct BoundedReadTarget {
    int fd;
    std::size_t maxBytes;
    off_t knownSize;
};

ReadOutcome readAllBounded(const BoundedReadTarget& target) {
    std::string out;
    if (target.knownSize > 0) out.reserve(static_cast<std::size_t>(target.knownSize));
    std::array<char, kReadChunkSize> buf{};
    for (;;) {
        const ssize_t n = ::read(target.fd, buf.data(), buf.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            return {.kind = ReadOutcome::Kind::Failed, .err = err, .detail = errnoMessage(err)};
        }
        if (n == 0) break;
        const auto chunk = static_cast<std::size_t>(n);
        if (out.size() + chunk > target.maxBytes) {
            return {.kind = ReadOutcome::Kind::TooLarge,
                    .err = 0,
                    .detail = tooLargeDetail(out.size() + chunk, target.maxBytes)};
        }
        out.append(buf.data(), chunk);
    }
    return {.kind = ReadOutcome::Kind::Bytes, .bytes = std::move(out)};
}

bool writeAll(int fd, std::string_view content, int& outErr) {
    std::size_t written = 0;
    while (written < content.size()) {
        const ssize_t n = ::write(fd, content.data() + written, content.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            outErr = errno;
            return false;
        }
        written += static_cast<std::size_t>(n);
    }
    return true;
}

WriteOutcome notWrittenError(std::string_view operation, const fs::path& path, int err) {
    return {.kind = WriteOutcome::Kind::NotWritten,
            .error = {core::Error::Code::Io, ioFailureText(operation, path, err)}};
}

std::optional<WriteOutcome> writeAndSyncTmp(const fs::path& tmp, std::string_view content) {
    ScopedFd tmpFd(::open(tmp.c_str(),  // NOLINT(cppcoreguidelines-pro-type-vararg)
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, kTmpFileMode));
    if (!tmpFd.valid()) return notWrittenError("open", tmp, errno);

    int writeErr = 0;
    if (!writeAll(tmpFd.get(), content, writeErr)) {
        (void)tmpFd.close();
        (void)::unlink(tmp.c_str());
        return notWrittenError("write", tmp, writeErr);
    }
    if (::fsync(tmpFd.get()) != 0) {
        const int err = errno;
        (void)tmpFd.close();
        (void)::unlink(tmp.c_str());
        return notWrittenError("fsync", tmp, err);
    }
    if (tmpFd.close() != 0) {
        const int err = errno;
        (void)::unlink(tmp.c_str());
        return notWrittenError("close", tmp, err);
    }
    return std::nullopt;
}

}  // namespace

bool isValidUtf8(std::string_view text) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t len = utf8SequenceLength(text, pos);
        if (len == 0) return false;
        pos += len;
    }
    return true;
}

std::string escapeForMessage(std::string_view text) {
    static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                  '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        if (text[pos] == '\\') {
            out += "\\x5c";
            ++pos;
            continue;
        }
        const std::size_t len = utf8SequenceLength(text, pos);
        if (len > 0) {
            out.append(text.substr(pos, len));
            pos += len;
            continue;
        }
        const std::uint8_t byte = byteAt(text, pos);
        out += "\\x";
        out.push_back(kHex.at((byte >> kNibbleShift) & kLowNibbleMask));
        out.push_back(kHex.at(byte & kLowNibbleMask));
        ++pos;
    }
    return out;
}

std::string ioFailureText(std::string_view operation, const fs::path& path, int err) {
    return std::string(operation) + " " + escapeForMessage(path.string()) + ": " +
           errnoMessage(err);
}

ReadOutcome readFileBounded(const fs::path& path, std::size_t maxBytes) {
    const ScopedFd fd(::open(path.c_str(),  // NOLINT(cppcoreguidelines-pro-type-vararg)
                             O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (!fd.valid()) {
        const int err = errno;
        if (err == ENOENT) return {.kind = ReadOutcome::Kind::Absent, .err = err};
        return {.kind = ReadOutcome::Kind::Failed, .err = err, .detail = errnoMessage(err)};
    }
    struct stat st = {};
    if (::fstat(fd.get(), &st) != 0) {
        const int err = errno;
        return {.kind = ReadOutcome::Kind::Failed, .err = err, .detail = errnoMessage(err)};
    }
    if (!S_ISREG(st.st_mode)) {
        return {.kind = ReadOutcome::Kind::Failed, .err = 0, .detail = "not a regular file"};
    }
    if (st.st_size > 0 && static_cast<std::uintmax_t>(st.st_size) > maxBytes) {
        return {.kind = ReadOutcome::Kind::TooLarge,
                .err = 0,
                .detail = tooLargeDetail(static_cast<std::size_t>(st.st_size), maxBytes)};
    }
    return readAllBounded({fd.get(), maxBytes, st.st_size});
}

DirListing listDirectory(const fs::path& dir) {
    const ScopedDir d(::opendir(dir.c_str()));
    if (d.get() == nullptr) {
        const int err = errno;
        if (err == ENOENT) return {.kind = DirListing::Kind::Absent, .err = err};
        return {.kind = DirListing::Kind::Failed, .err = err, .detail = errnoMessage(err)};
    }
    DirListing out{.kind = DirListing::Kind::Names};
    for (;;) {
        errno = 0;
        const dirent* ent = ::readdir(d.get());
        if (ent == nullptr) {
            if (errno != 0) {
                const int err = errno;
                return {.kind = DirListing::Kind::Failed, .err = err, .detail = errnoMessage(err)};
            }
            break;
        }
        const std::string_view name(&ent->d_name[0]);
        if (name == "." || name == "..") continue;
        out.names.emplace_back(name);
    }
    return out;
}

// fileName is always a short store-owned name and content a JSON/config
// document; call sites read naturally, so a swap isn't a realistic mistake.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
WriteOutcome atomicWriteFile(const fs::path& dir, const std::string& fileName,
                             const std::string& content) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return notWrittenError("create directory", dir, ec.value());

    const ScopedFd dirFd(::open(dir.c_str(),  // NOLINT(cppcoreguidelines-pro-type-vararg)
                                O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!dirFd.valid()) return notWrittenError("open directory", dir, errno);

    const fs::path tmp = dir / (fileName + ".tmp");
    if (auto err = writeAndSyncTmp(tmp, content)) return *err;

    const fs::path target = dir / fileName;
    if (::rename(tmp.c_str(), target.c_str()) != 0) {
        const int err = errno;
        (void)::unlink(tmp.c_str());
        return notWrittenError("rename", target, err);
    }
    if (::fsync(dirFd.get()) != 0) {
        return {.kind = WriteOutcome::Kind::WrittenNotDurable,
                .error = {core::Error::Code::Io, ioFailureText("fsync directory", dir, errno)}};
    }
    return {.kind = WriteOutcome::Kind::Durable, .error = {core::Error::Code::Io, {}}};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
core::Result<void> syncFileAndDir(const fs::path& dir, const std::string& fileName) {
    const fs::path file = dir / fileName;
    ScopedFd fileFd(::open(file.c_str(),  // NOLINT(cppcoreguidelines-pro-type-vararg)
                           O_RDONLY | O_CLOEXEC));
    if (!fileFd.valid())
        return core::makeError(core::Error::Code::Io, ioFailureText("open", file, errno));
    if (::fsync(fileFd.get()) != 0)
        return core::makeError(core::Error::Code::Io, ioFailureText("fsync", file, errno));
    if (fileFd.close() != 0)
        return core::makeError(core::Error::Code::Io, ioFailureText("close", file, errno));

    ScopedFd dirFd(::open(dir.c_str(),  // NOLINT(cppcoreguidelines-pro-type-vararg)
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!dirFd.valid())
        return core::makeError(core::Error::Code::Io, ioFailureText("open directory", dir, errno));
    if (::fsync(dirFd.get()) != 0)
        return core::makeError(core::Error::Code::Io, ioFailureText("fsync directory", dir, errno));
    if (dirFd.close() != 0)
        return core::makeError(core::Error::Code::Io, ioFailureText("close directory", dir, errno));
    return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
core::Result<std::string> quarantineFile(const fs::path& dir, const std::string& fileName) {
    const std::string base = fileName + ".bad-" + std::to_string(std::time(nullptr));
    std::string badName = base;
    for (int n = 1;; ++n) {
        struct stat st = {};
        const fs::path candidate = dir / badName;
        if (::lstat(candidate.c_str(), &st) != 0) {
            if (errno == ENOENT) break;
            return core::makeError(core::Error::Code::Io, ioFailureText("stat", candidate, errno));
        }
        badName = base;
        badName += '.';
        badName += std::to_string(n);
    }
    const fs::path source = dir / fileName;
    if (::rename(source.c_str(), (dir / badName).c_str()) != 0)
        return core::makeError(core::Error::Code::Io, ioFailureText("quarantine", source, errno));
    return badName;
}

std::vector<std::string> cleanupTempFiles(const fs::path& dir, bool (*matches)(std::string_view)) {
    std::vector<std::string> removed;
    if (matches == nullptr) return removed;
    const DirListing listing = listDirectory(dir);
    if (listing.kind != DirListing::Kind::Names) return removed;
    for (const auto& name : listing.names) {
        if (!matches(name)) continue;
        const fs::path candidate = dir / name;
        struct stat st = {};
        if (::lstat(candidate.c_str(), &st) != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;
        if (::unlink(candidate.c_str()) == 0) removed.push_back(name);
    }
    std::ranges::sort(removed);
    return removed;
}

}  // namespace devmgr::daemon
