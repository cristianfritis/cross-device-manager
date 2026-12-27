#pragma once
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "devmgr/core/result.hpp"

namespace devmgr::daemon {

// Shared file-discipline helpers for the daemon's persistent stores
// (state.json, snapshots, modprobe.d). Every read and directory listing
// classifies errors explicitly rather than collapsing them to absence or
// corruption, and writes distinguish "not written" from "written, durability
// unconfirmed".

struct ReadOutcome {
    enum class Kind { Absent, Bytes, TooLarge, Failed };
    Kind kind = Kind::Failed;
    std::string bytes;
    int err = 0;
    std::string detail;
};

// Reads a regular file up to `maxBytes` using open(O_NONBLOCK)/fstat/read so a
// FIFO or device node never blocks the daemon and a mid-read I/O error yields
// Failed rather than truncated bytes or an exception. Only ENOENT yields Absent.
ReadOutcome readFileBounded(const std::filesystem::path& path, std::size_t maxBytes);

struct DirListing {
    enum class Kind { Absent, Names, Failed };
    Kind kind = Kind::Failed;
    std::vector<std::string> names;
    int err = 0;
    std::string detail;
};

// Lists entry names inside `dir` (excluding "." and ".."). Only ENOENT on open
// yields Absent; other open errors and readdir errors yield Failed.
DirListing listDirectory(const std::filesystem::path& dir);

// Three-valued write result so callers can distinguish "nothing replaced on
// disk" (safe to roll back) from "new content is on disk, but the final
// directory fsync failed" (memory must follow disk; no rollback).
struct [[nodiscard]] WriteOutcome {
    enum class Kind { NotWritten, Durable, WrittenNotDurable };
    Kind kind = Kind::NotWritten;
    core::Error error{core::Error::Code::Io, {}};

    [[nodiscard]] core::Result<void> toResult() const {
        if (kind == Kind::Durable) return {};
        return tl::unexpected(error);
    }
};

// Writes `content` to <dir>/<fileName> with the tmp+fsync+rename idiom
// (create `dir` if missing, open `dir` before writing, write <fileName>.tmp,
// fsync file, close, rename, fsync directory). Only a failure of the final
// directory fsync produces WrittenNotDurable.
WriteOutcome atomicWriteFile(const std::filesystem::path& dir, const std::string& fileName,
                             const std::string& content);

// Flushes an existing file and its parent directory to disk.
core::Result<void> syncFileAndDir(const std::filesystem::path& dir, const std::string& fileName);

// Moves <dir>/<fileName> aside to "<fileName>.bad-<timestamp>[.n]" so corrupt
// evidence is never silently overwritten or destroyed. Returns the quarantine
// file name (not the full path), or an Io error if the rename fails.
core::Result<std::string> quarantineFile(const std::filesystem::path& dir,
                                         const std::string& fileName);

// Best-effort removal of leftover regular temporary files inside `dir` whose
// filenames satisfy `matches`. Uses lstat() so directories and symlinks are
// never removed or followed, ignores absent/unreadable directories, and
// returns the names of files removed (sorted).
std::vector<std::string> cleanupTempFiles(const std::filesystem::path& dir,
                                          bool (*matches)(std::string_view));

// Strict RFC 3629 UTF-8 validator (NUL is valid; overlongs, surrogates, and
// codepoints above U+10FFFF are rejected).
bool isValidUtf8(std::string_view text);

// Returns a valid UTF-8 string where invalid UTF-8 bytes and backslashes are
// escaped as `\xNN` (lowercase hex), making the mapping injective.
std::string escapeForMessage(std::string_view text);

// Formats "<operation> <escaped path>: <strerror>" for store/capture refusals.
std::string ioFailureText(std::string_view operation, const std::filesystem::path& path, int err);

}  // namespace devmgr::daemon
