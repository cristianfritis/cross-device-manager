#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace devmgr::test {

// Cross-platform RAII temporary directory helper (no POSIX headers or /tmp
// literals). Exclusively acquires a brand-new directory via create_directory(),
// retries bounded attempts on name collisions, and deletes only the directory
// it created.
class ScopedTempDir {
   public:
    static constexpr std::size_t kDefaultMaxAttempts = 64;

    explicit ScopedTempDir(std::string_view prefix = "devmgr-test")
        : ScopedTempDir(create(std::filesystem::temp_directory_path(), prefix)) {}

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    ScopedTempDir(ScopedTempDir&& other) noexcept
        : path_(std::move(other.path_)), owned_(std::exchange(other.owned_, false)) {}

    ScopedTempDir& operator=(ScopedTempDir&& other) noexcept {
        if (this != &other) {
            cleanup();
            path_ = std::move(other.path_);
            owned_ = std::exchange(other.owned_, false);
        }
        return *this;
    }

    ~ScopedTempDir() { cleanup(); }

    static ScopedTempDir create(const std::filesystem::path& baseDir,
                                std::string_view prefix = "devmgr-test",
                                std::size_t maxAttempts = kDefaultMaxAttempts) {
        return createWithGenerator(
            baseDir, prefix, [](std::size_t /*attempt*/) { return defaultSuffix(); }, maxAttempts);
    }

    // Deterministic entry point for collision-retry unit tests.
    static ScopedTempDir createWithGenerator(
        const std::filesystem::path& baseDir, std::string_view prefix,
        const std::function<std::string(std::size_t)>& suffixGenerator,
        std::size_t maxAttempts = kDefaultMaxAttempts) {
        if (maxAttempts == 0) {
            throw std::invalid_argument("ScopedTempDir: maxAttempts must be > 0");
        }
        for (std::size_t attempt = 0; attempt < maxAttempts; ++attempt) {
            const auto candidate = baseDir / (std::string(prefix) + "-" + suffixGenerator(attempt));
            std::error_code ec;
            // create_directory() returns true ONLY when it exclusively created
            // a new directory; an existing directory returns false with !ec.
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                return {candidate, /*owned=*/true};
            }
            if (isCollision(candidate, ec)) {
                continue;
            }
            throw std::runtime_error("ScopedTempDir: create_directory failed for '" +
                                     candidate.string() + "': " + ec.message());
        }
        throw std::runtime_error(
            "ScopedTempDir: failed to exclusively create unique directory after " +
            std::to_string(maxAttempts) + " attempts");
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] std::string string() const { return path_.string(); }
    [[nodiscard]] bool owned() const noexcept { return owned_; }

   private:
    ScopedTempDir(std::filesystem::path path, bool owned) noexcept
        : path_(std::move(path)), owned_(owned) {}

    void cleanup() noexcept {
        if (!owned_ || path_.empty()) return;
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        owned_ = false;
    }

    static bool isCollision(const std::filesystem::path& candidate,
                            const std::error_code& createEc) noexcept {
        if (!createEc || createEc == std::errc::file_exists) return true;
        std::error_code statusEc;
        return std::filesystem::exists(candidate, statusEc);
    }

    static std::string defaultSuffix() {
        static constexpr unsigned kHighWordShift = 32U;
        static constexpr int kHexWidth64 = 16;
        static std::atomic<std::uint64_t> counter{0};
        const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        std::random_device rd;
        std::mt19937_64 gen((static_cast<std::uint64_t>(rd()) << kHighWordShift) ^
                            static_cast<std::uint64_t>(rd()));
        const std::uint64_t rnd = gen();
        std::ostringstream oss;
        oss << now << "-" << seq << "-" << std::hex << std::setw(kHexWidth64) << std::setfill('0')
            << rnd;
        return oss.str();
    }

    std::filesystem::path path_;
    bool owned_ = false;
};

}  // namespace devmgr::test
