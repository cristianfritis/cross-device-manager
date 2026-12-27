#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "devmgr/daemon/atomic_file.hpp"
#include "support/without_dac.hpp"

namespace fs = std::filesystem;
using devmgr::daemon::atomicWriteFile;
using devmgr::daemon::cleanupTempFiles;
using devmgr::daemon::DirListing;
using devmgr::daemon::escapeForMessage;
using devmgr::daemon::ioFailureText;
using devmgr::daemon::isValidUtf8;
using devmgr::daemon::listDirectory;
using devmgr::daemon::quarantineFile;
using devmgr::daemon::readFileBounded;
using devmgr::daemon::ReadOutcome;
using devmgr::daemon::WriteOutcome;

namespace {

std::string hexDump(std::string_view s) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (unsigned char c : s) {
        out << std::setw(2) << static_cast<unsigned>(c) << ' ';
    }
    return out.str();
}

bool jsonAcceptsString(const std::string& s) {
    try {
        (void)nlohmann::json(s).dump();
        return true;
    } catch (const nlohmann::json::type_error&) {
        return false;
    }
}

}  // namespace

class AtomicFileTest : public ::testing::Test {
   protected:
    fs::path dir_;
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("devmgr-atomic-" + std::to_string(::getpid()) + "-" +
                std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        if (fs::exists(dir_, ec)) {
            fs::permissions(dir_, fs::perms::owner_all, fs::perm_options::replace, ec);
            for (const auto& entry : fs::directory_iterator(dir_, ec)) {
                fs::permissions(entry.path(), fs::perms::owner_all, fs::perm_options::replace, ec);
            }
        }
        fs::remove_all(dir_, ec);
    }

    void writeText(const fs::path& p, const std::string& content) const {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
};

TEST_F(AtomicFileTest, WithoutDacSelfTestMode000IsUnreadable) {
    const fs::path target = dir_ / "secret.txt";
    writeText(target, "secret");
    ASSERT_EQ(::chmod(target.c_str(), 0000), 0);

    const int rc = devmgr::test::runWithoutDac([&target]() -> int {
        const int fd = ::open(target.c_str(), O_RDONLY);
        if (fd >= 0) {
            ::close(fd);
            return 2;
        }
        return errno == EACCES ? 0 : 3;
    });
    EXPECT_EQ(rc, 0);
}

TEST_F(AtomicFileTest, ReadFileBoundedClassifiesAbsentBytesAndLimit) {
    const auto absent = readFileBounded(dir_ / "missing.json", 64);
    EXPECT_EQ(absent.kind, ReadOutcome::Kind::Absent);
    EXPECT_EQ(absent.err, ENOENT);

    const fs::path exact = dir_ / "exact.txt";
    writeText(exact, "12345");
    const auto ok = readFileBounded(exact, 5);
    EXPECT_EQ(ok.kind, ReadOutcome::Kind::Bytes);
    EXPECT_EQ(ok.bytes, "12345");

    const fs::path over = dir_ / "over.txt";
    writeText(over, "123456");
    const auto tooLarge = readFileBounded(over, 5);
    EXPECT_EQ(tooLarge.kind, ReadOutcome::Kind::TooLarge);
    EXPECT_NE(tooLarge.detail.find("6 bytes; limit 5"), std::string::npos);
}

TEST_F(AtomicFileTest, ReadFileBoundedRejectsDirectorySymlinkLoopEioFifoAndMode000) {
    const fs::path subdir = dir_ / "subdir";
    fs::create_directories(subdir);
    const auto dirRes = readFileBounded(subdir, 1024);
    EXPECT_EQ(dirRes.kind, ReadOutcome::Kind::Failed);
    EXPECT_NE(dirRes.detail.find("not a regular file"), std::string::npos);

    const fs::path loopA = dir_ / "loop-a";
    const fs::path loopB = dir_ / "loop-b";
    fs::create_symlink(loopB, loopA);
    fs::create_symlink(loopA, loopB);
    const auto loopRes = readFileBounded(loopA, 1024);
    EXPECT_EQ(loopRes.kind, ReadOutcome::Kind::Failed);
    EXPECT_EQ(loopRes.err, ELOOP);

    const fs::path procMem = dir_ / "mem-link";
    fs::create_symlink("/proc/self/mem", procMem);
    const auto memRes = readFileBounded(procMem, 1024);
    EXPECT_EQ(memRes.kind, ReadOutcome::Kind::Failed);
    EXPECT_EQ(memRes.err, EIO);

    const fs::path fifo = dir_ / "pipe";
    ASSERT_EQ(::mkfifo(fifo.c_str(), 0600), 0);
    const auto fifoRes = readFileBounded(fifo, 1024);
    EXPECT_EQ(fifoRes.kind, ReadOutcome::Kind::Failed);
    EXPECT_NE(fifoRes.detail.find("not a regular file"), std::string::npos);

    const fs::path secret = dir_ / "mode000.txt";
    writeText(secret, "hidden");
    ASSERT_EQ(::chmod(secret.c_str(), 0000), 0);
    const int rc = devmgr::test::runWithoutDac([&secret]() -> int {
        const auto res = readFileBounded(secret, 1024);
        if (res.kind != ReadOutcome::Kind::Failed) return 2;
        if (res.err != EACCES) return 3;
        return 0;
    });
    EXPECT_EQ(rc, 0);
}

TEST_F(AtomicFileTest, ListDirectoryClassifiesAbsentNamesAndNotDir) {
    EXPECT_EQ(listDirectory(dir_ / "missing").kind, DirListing::Kind::Absent);

    writeText(dir_ / "alpha.txt", "a");
    writeText(dir_ / "beta.txt", "b");
    const auto listing = listDirectory(dir_);
    ASSERT_EQ(listing.kind, DirListing::Kind::Names);
    EXPECT_EQ(listing.names.size(), 2u);

    const auto fileAsDir = listDirectory(dir_ / "alpha.txt");
    EXPECT_EQ(fileAsDir.kind, DirListing::Kind::Failed);
    EXPECT_EQ(fileAsDir.err, ENOTDIR);
}

TEST_F(AtomicFileTest, AtomicWriteFileHandlesDurableAndFailureCases) {
    const auto durable = atomicWriteFile(dir_ / "store", "state.json", "{\"ok\":true}");
    EXPECT_EQ(durable.kind, WriteOutcome::Kind::Durable);
    EXPECT_TRUE(durable.toResult().has_value());
    const auto readBack = readFileBounded(dir_ / "store/state.json", 1024);
    ASSERT_EQ(readBack.kind, ReadOutcome::Kind::Bytes);
    EXPECT_EQ(readBack.bytes, "{\"ok\":true}");

    // <name>.tmp as a directory forces NotWritten; target stays untouched.
    fs::create_directories(dir_ / "store/state.json.tmp");
    const auto blocked = atomicWriteFile(dir_ / "store", "state.json", "{\"ok\":false}");
    EXPECT_EQ(blocked.kind, WriteOutcome::Kind::NotWritten);
    EXPECT_FALSE(blocked.toResult().has_value());
    EXPECT_TRUE(fs::is_directory(dir_ / "store/state.json.tmp"));
    EXPECT_EQ(readFileBounded(dir_ / "store/state.json", 1024).bytes, "{\"ok\":true}");

    // Directory path occupied by a regular file -> NotWritten.
    const fs::path regularDir = dir_ / "not-a-dir";
    writeText(regularDir, "file");
    const auto notDir = atomicWriteFile(regularDir, "item.json", "x");
    EXPECT_EQ(notDir.kind, WriteOutcome::Kind::NotWritten);
}

TEST_F(AtomicFileTest, CleanupTempFilesRemovesMatchingRegularFilesOnly) {
    auto isTmp = [](std::string_view name) { return name.ends_with(".tmp"); };
    EXPECT_TRUE(cleanupTempFiles(dir_ / "missing", isTmp).empty());

    writeText(dir_ / "a.tmp", "stale-a");
    writeText(dir_ / "b.tmp", "stale-b");
    writeText(dir_ / "keep.json", "keep");
    fs::create_directories(dir_ / "dir.tmp");
    fs::create_symlink(dir_ / "keep.json", dir_ / "link.tmp");

    const auto removed = cleanupTempFiles(dir_, isTmp);
    ASSERT_EQ(removed.size(), 2u);
    EXPECT_EQ(removed[0], "a.tmp");
    EXPECT_EQ(removed[1], "b.tmp");
    EXPECT_FALSE(fs::exists(dir_ / "a.tmp"));
    EXPECT_FALSE(fs::exists(dir_ / "b.tmp"));
    EXPECT_TRUE(fs::exists(dir_ / "keep.json"));
    EXPECT_TRUE(fs::is_directory(dir_ / "dir.tmp"));
    EXPECT_TRUE(fs::is_symlink(dir_ / "link.tmp"));
}

TEST_F(AtomicFileTest, QuarantineFileReportsErrorWhenRenameFails) {
    const fs::path victim = dir_ / "victim.json";
    writeText(victim, "{bad");
    ASSERT_EQ(::chmod(dir_.c_str(), 0555), 0);

    const int rc = devmgr::test::runWithoutDac([this]() -> int {
        const auto q = quarantineFile(dir_, "victim.json");
        if (q.has_value()) return 2;
        if (q.error().code != devmgr::core::Error::Code::Io) return 3;
        return 0;
    });
    ASSERT_EQ(::chmod(dir_.c_str(), 0755), 0);
    EXPECT_EQ(rc, 0);
    EXPECT_TRUE(fs::exists(victim));

    const auto ok = quarantineFile(dir_, "victim.json");
    ASSERT_TRUE(ok.has_value()) << ok.error().message;
    EXPECT_NE(ok->find("victim.json.bad-"), std::string::npos);
    EXPECT_FALSE(fs::exists(victim));
    EXPECT_TRUE(fs::exists(dir_ / *ok));
}

TEST_F(AtomicFileTest, EscapeForMessageAndIoFailureTextEscapeInvalidBytesAndBackslash) {
    EXPECT_EQ(escapeForMessage("plain/path/caf\xc3\xa9"), "plain/path/caf\xc3\xa9");
    EXPECT_EQ(escapeForMessage(std::string("a\\b\xe9\xff", 5)), "a\\x5cb\\xe9\\xff");

    const fs::path weird = dir_ / std::string("devmgr-\xe9.conf");
    const std::string text = ioFailureText("read modprobe", weird, EACCES);
    EXPECT_TRUE(isValidUtf8(text));
    EXPECT_NE(text.find("read modprobe"), std::string::npos);
    EXPECT_NE(text.find("devmgr-\\xe9.conf"), std::string::npos);
    EXPECT_NE(text.find("Permission denied"), std::string::npos);
}

TEST_F(AtomicFileTest, Utf8BoundaryTableMatchesRfc3629) {
    const std::vector<std::pair<std::string, bool>> cases = {
        {"", true},
        {"ascii-123", true},
        {std::string(1, '\0'), true},
        {std::string("\x7f"), true},
        {std::string("\xc2\x80"), true},          // U+0080
        {std::string("\xdf\xbf"), true},          // U+07FF
        {std::string("\xe0\xa0\x80"), true},      // U+0800
        {std::string("\xef\xbf\xbf"), true},      // U+FFFF
        {std::string("\xf0\x90\x80\x80"), true},  // U+10000
        {std::string("\xf4\x8f\xbf\xbf"), true},  // U+10FFFF
        // Overlong forms
        {std::string("\xc0\x80"), false},
        {std::string("\xe0\x80\x80"), false},
        {std::string("\xf0\x80\x80\x80"), false},
        // UTF-16 surrogates
        {std::string("\xed\xa0\x80"), false},
        {std::string("\xed\xbf\xbf"), false},
        // Above U+10FFFF and F5..FF leads
        {std::string("\xf4\x90\x80\x80"), false},
        {std::string("\xf5\x80\x80\x80"), false},
        {std::string("\xff"), false},
        // Lone continuation & truncated sequences
        {std::string("\x80"), false},
        {std::string("\xc2"), false},
        {std::string("\xe2\x82"), false},
        {std::string("\xf0\x90\x80"), false},
    };
    for (const auto& [input, expected] : cases) {
        EXPECT_EQ(isValidUtf8(input), expected) << "hex=" << hexDump(input);
        EXPECT_EQ(isValidUtf8(input), jsonAcceptsString(input)) << "hex=" << hexDump(input);
    }
}

TEST_F(AtomicFileTest, Utf8AndEscapeSeededPropertyTest) {
    constexpr std::uint64_t kSeed = 0x20261201ULL;
    constexpr int kCount = 10000;
    std::mt19937_64 rng(kSeed);
    std::uniform_int_distribution<int> lenDist(0, 16);
    std::uniform_int_distribution<int> byteDist(0, 255);
    std::uniform_int_distribution<int> leadDist(0xC0, 0xF4);
    std::uniform_int_distribution<int> contDist(0x80, 0xBF);
    std::uniform_int_distribution<int> kindDist(0, 9);

    std::unordered_map<std::string, std::string> escapedToRaw;
    escapedToRaw.reserve(kCount + 8);

    auto checkInput = [&](const std::string& raw) {
        const bool valid = isValidUtf8(raw);
        const bool oracle = jsonAcceptsString(raw);
        ASSERT_EQ(valid, oracle) << "seed=" << kSeed << " hex=" << hexDump(raw);

        const std::string escaped = escapeForMessage(raw);
        ASSERT_TRUE(isValidUtf8(escaped)) << "seed=" << kSeed << " hex=" << hexDump(raw);

        const auto [it, inserted] = escapedToRaw.emplace(escaped, raw);
        if (!inserted) {
            ASSERT_EQ(it->second, raw) << "collision seed=" << kSeed << " a=" << hexDump(it->second)
                                       << " b=" << hexDump(raw) << " escaped=" << escaped;
        }
    };

    // Targeted literal-\xNN and backslash cases to exercise injectivity.
    for (const std::string& targeted :
         {std::string("\\xe9"), std::string("\xe9"), std::string("\\x5c"), std::string("\\"),
          std::string("a\\b\xff"),
          std::string("a\x5c"
                      "b\xff")}) {
        checkInput(targeted);
    }

    for (int i = 0; i < kCount; ++i) {
        std::string raw;
        const int targetLen = lenDist(rng);
        if (i < kCount / 2) {
            for (int j = 0; j < targetLen; ++j) raw.push_back(static_cast<char>(byteDist(rng)));
        } else {
            while (static_cast<int>(raw.size()) < targetLen) {
                const int k = kindDist(rng);
                if (k == 0) {
                    raw.push_back('\\');
                } else if (k == 1) {
                    raw.push_back(static_cast<char>(byteDist(rng)));
                } else {
                    const int lead = leadDist(rng);
                    raw.push_back(static_cast<char>(lead));
                    const int conts = (lead < 0xE0) ? 1 : (lead < 0xF0 ? 2 : 3);
                    for (int c = 0; c < conts && static_cast<int>(raw.size()) < targetLen; ++c) {
                        const int byte = (k == 2) ? byteDist(rng) : contDist(rng);
                        raw.push_back(static_cast<char>(byte));
                    }
                }
            }
        }
        checkInput(raw);
    }
}
