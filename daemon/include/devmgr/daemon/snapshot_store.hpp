#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "devmgr/core/result.hpp"
#include "devmgr/core/snapshot_models.hpp"

namespace devmgr::daemon {

// Pruning policy (snapshot-store spec): at most this many auto-trigger
// snapshots are kept; manual snapshots are exempt and live until deleted.
inline constexpr std::size_t kKeepAutoSnapshots = 20;

// Storage seam for the backup-rollback engine (design decision 5): v1 is one
// JSON file per snapshot + a HEAD pointer file; the post-beta 0.6
// content-addressed backend replaces the implementation behind this same
// interface. Ids are content hashes (SHA-256 of the canonical payload
// serialization), parents link snapshots into a linear history.
class ISnapshotStore {
   public:
    virtual ~ISnapshotStore() = default;

    // Persists a snapshot of `payload` chained onto HEAD and returns its id.
    // Verifies (and flushes) any existing file on dedupe/reuse, promotes an
    // auto snapshot to manual when requested, repairs missing/corrupt files
    // without self-parenting, and prunes auto snapshots outside `protectedIds`
    // and the returned id. Refuses unreadable, oversized, or unconfirmed writes
    // with Io.
    virtual core::Result<std::string> put(const core::SnapshotPayload& payload,
                                          core::SnapshotTrigger trigger,
                                          const core::SnapshotReason& reason,
                                          std::int64_t createdAtUtc,
                                          const std::set<std::string>& protectedIds = {}) = 0;

    // Metadata of every snapshot in the store, newest first — one row per id,
    // including quarantined (.bad-*, health=Corrupt) and unusable-but-present
    // files (newer formatVersion, unreadable, or oversized: health=Unsupported,
    // left untouched). Directory listing failure returns Io.
    virtual core::Result<std::vector<core::SnapshotMeta>> list() = 0;

    // Full document, integrity-verified: absent returns NotFound; unreadable,
    // oversized, or corrupt (quarantined) returns Io; newer formatVersion
    // returns Unsupported (file untouched).
    virtual core::Result<core::Snapshot> read(const std::string& id) = 0;

    // Deletes the named snapshot. Deleting the snapshot HEAD names moves HEAD
    // to its parent. Corrupt, unreadable, oversized, and future-format files
    // are refused.
    virtual core::Result<void> remove(const std::string& id) = 0;

    // Id HEAD currently names, nullopt when absent/empty/unparseable; Io if
    // HEAD cannot be read.
    virtual core::Result<std::optional<std::string>> head() = 0;
};

// v1 on-disk layout under `dir` (production: /var/lib/devmgrd/snapshots):
//   <id>.json   one pretty-printed snapshot document, id = payload SHA-256
//   HEAD        the most recent snapshot id
// All writes use the shared tmp+fsync+rename idiom; only files read in full
// that fail content/hash validation are quarantined to <name>.bad-<timestamp>,
// never deleted (evidence rule).
// Thread-safe (internal mutex) — callers still serialize mutating ACTIONS via
// the daemon apply mutex; this lock only guards store files, mirroring
// StateStore's discipline.
class JsonSnapshotStore final : public ISnapshotStore {
   public:
    explicit JsonSnapshotStore(std::string dirPath);

    core::Result<std::string> put(const core::SnapshotPayload& payload,
                                  core::SnapshotTrigger trigger, const core::SnapshotReason& reason,
                                  std::int64_t createdAtUtc,
                                  const std::set<std::string>& protectedIds = {}) override;
    core::Result<std::vector<core::SnapshotMeta>> list() override;
    core::Result<core::Snapshot> read(const std::string& id) override;
    core::Result<void> remove(const std::string& id) override;
    core::Result<std::optional<std::string>> head() override;

    // Best-effort startup cleanup of leftover regular HEAD.tmp and *.json.tmp
    // files left behind by an interrupted write. Returns removed filenames.
    std::vector<std::string> cleanupStaleTempFiles();

   private:
    struct ReadResult {
        enum class Disposition { Healthy, Absent, Quarantined, Untouched };
        core::Result<core::Snapshot> snap;
        Disposition disposition = Disposition::Absent;
        std::optional<std::string> recoveredParent;
        std::optional<core::SnapshotMeta> untouchedMeta;
    };

    ReadResult readLocked(const std::string& id);
    [[nodiscard]] ReadResult readMissingLocked(const std::string& id) const;
    [[nodiscard]] ReadResult quarantineInvalidLocked(
        const std::string& id, const char* what, core::SnapshotMeta fallbackMeta,
        const std::optional<std::string>& recoveredParent) const;
    [[nodiscard]] core::Result<std::optional<std::string>> headLocked() const;
    core::Result<std::vector<core::SnapshotMeta>> scanLocked();
    core::SnapshotMeta scanOneLocked(const std::string& id);
    void pruneLocked(const std::set<std::string>& keep);

    std::string dir_;
    std::mutex mutex_;
};

}  // namespace devmgr::daemon
