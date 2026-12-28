#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "fakes/scoped_temp_dir.hpp"

namespace {

namespace fs = std::filesystem;
using devmgr::test::ScopedTempDir;

TEST(ScopedTempDirTest, CreatesDirectoryAndRemovesItOnDestruction) {
    fs::path created;
    {
        const ScopedTempDir dir("devmgr-scoped-basic");
        created = dir.path();
        EXPECT_TRUE(dir.owned());
        EXPECT_TRUE(fs::is_directory(created));
        std::ofstream(created / "marker.txt") << "temp";
        EXPECT_TRUE(fs::exists(created / "marker.txt"));
    }
    EXPECT_FALSE(fs::exists(created));
}

TEST(ScopedTempDirTest, ForcedCollisionRetriesAndNeverDeletesPreExistingDirectory) {
    const ScopedTempDir parent("devmgr-scoped-parent");
    const fs::path preExistingDir = parent.path() / "probe-slot0";
    ASSERT_TRUE(fs::create_directory(preExistingDir));
    const fs::path sentinel = preExistingDir / "keep.txt";
    {
        std::ofstream out(sentinel);
        out << "do-not-delete";
    }
    const fs::path preExistingFile = parent.path() / "probe-slot1";
    {
        std::ofstream out(preExistingFile);
        out << "file-collision";
    }

    std::size_t attemptsSeen = 0;
    fs::path acquiredPath;
    {
        const auto acquired = ScopedTempDir::createWithGenerator(
            parent.path(), "probe",
            [&attemptsSeen](std::size_t attempt) {
                ++attemptsSeen;
                return "slot" + std::to_string(attempt);
            },
            /*maxAttempts=*/8);
        acquiredPath = acquired.path();
        EXPECT_EQ(attemptsSeen, 3U);
        EXPECT_EQ(acquiredPath, parent.path() / "probe-slot2");
        EXPECT_TRUE(acquired.owned());
        EXPECT_TRUE(fs::is_directory(acquiredPath));
    }

    // Only the newly created directory is removed; both pre-existing colliding
    // entries remain intact.
    EXPECT_FALSE(fs::exists(acquiredPath));
    EXPECT_TRUE(fs::is_directory(preExistingDir));
    EXPECT_TRUE(fs::is_regular_file(sentinel));
    EXPECT_TRUE(fs::is_regular_file(preExistingFile));
}

TEST(ScopedTempDirTest, ExhaustedCollisionsThrowWithoutDeletingExistingDirectory) {
    const ScopedTempDir parent("devmgr-scoped-exhaust");
    const fs::path occupied = parent.path() / "stuck-same";
    ASSERT_TRUE(fs::create_directory(occupied));
    const fs::path sentinel = occupied / "keep.txt";
    {
        std::ofstream out(sentinel);
        out << "intact";
    }

    EXPECT_THROW(
        (void)ScopedTempDir::createWithGenerator(
            parent.path(), "stuck", [](std::size_t /*attempt*/) { return std::string("same"); },
            /*maxAttempts=*/4),
        std::runtime_error);

    EXPECT_TRUE(fs::is_directory(occupied));
    EXPECT_TRUE(fs::is_regular_file(sentinel));
}

TEST(ScopedTempDirTest, MoveTransfersOwnershipCleanly) {
    fs::path dirPath;
    {
        ScopedTempDir first("devmgr-scoped-move");
        dirPath = first.path();
        const ScopedTempDir second(std::move(first));
        EXPECT_TRUE(second.owned());
        EXPECT_EQ(second.path(), dirPath);
        EXPECT_TRUE(fs::is_directory(dirPath));
    }
    EXPECT_FALSE(fs::exists(dirPath));
}

}  // namespace
