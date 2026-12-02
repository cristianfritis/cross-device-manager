#pragma once
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "devmgr/core/models.hpp"
#include "devmgr/core/result.hpp"
#include "devmgr/daemon/atomic_file.hpp"

namespace devmgr::daemon {

// /var/lib/devmgrd/state.json owner (spec §5.2). Only non-default state is
// stored; enable deletes the entry. Atomic writes (tmp+fsync+rename); invalid
// or unreadable files are never quarantined and fail load() with Io, putting
// the store into degraded state-store mode so writes are refused and state.json
// stays untouched until repaired. Thread-safe (internal mutex) — callers still
// serialize ACTIONS via the apply mutex; this lock only guards the entry list +
// file.
class StateStore {
   public:
    explicit StateStore(std::string dirPath);

    // Absent state.json -> empty store, healthy, success. Any other failure
    // (unreadable, oversized, invalid JSON, wrong shape, unknown version, bad
    // entry) leaves the file untouched, clears entries, marks the store
    // degraded with the load error, and returns Io.
    core::Result<void> load();

    bool isDegraded() const;
    std::optional<std::string> loadError() const;
    // Formatted Io refusal naming the load failure and restart instruction.
    core::Error degradedError() const;

    // Mutators serialize and write a copy to disk before updating memory,
    // returning WriteOutcome. NotWritten leaves memory unchanged (an unknown key
    // in setGuardSuspended/setLastSysfsPath returns NotWritten with NotFound).
    // WrittenNotDurable adopts the copy (disk already has it) and reports the
    // fsync failure.
    WriteOutcome upsert(const core::DisabledDeviceEntry& entry);  // keyed by entry.key
    WriteOutcome remove(const core::DeviceKey& key);
    // Atomically replaces the whole entry list (snapshot restore write-back).
    WriteOutcome replaceAll(std::vector<core::DisabledDeviceEntry> entries);
    WriteOutcome setGuardSuspended(const core::DeviceKey& key, bool suspended);
    WriteOutcome setLastSysfsPath(const core::DeviceKey& key, const std::string& path);

    std::vector<core::DisabledDeviceEntry> entries() const;
    std::optional<core::DisabledDeviceEntry> findFor(const core::Device& device) const;

   private:
    WriteOutcome commit(std::vector<core::DisabledDeviceEntry> next);  // callers hold mutex_
    std::string dir_;
    std::vector<core::DisabledDeviceEntry> entries_;
    std::optional<std::string> degradedReason_;
    mutable std::mutex mutex_;
};

}  // namespace devmgr::daemon
