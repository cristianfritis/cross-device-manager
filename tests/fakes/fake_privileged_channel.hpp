#pragma once
#include <atomic>
#include <string>
#include <vector>

#include "devmgr/pal/interfaces.hpp"

namespace devmgr::test {

// Records channel calls; `next` scripts the outcome.
class FakePrivilegedChannel final : public pal::IPrivilegedChannel {
   public:
    core::Result<void> setDeviceEnabled(const core::Device& device, bool enabled) override {
        calls.push_back({device.nativeId, enabled});
        return next;
    }
    core::Result<void> loadModule(const std::string& name) override {
        moduleCalls.push_back("load:" + name);
        return next;
    }
    core::Result<void> unloadModule(const std::string& name) override {
        moduleCalls.push_back("unload:" + name);
        return next;
    }
    core::Result<void> bindDriver(const core::Device& device, const std::string& driver) override {
        moduleCalls.push_back("bind:" + device.nativeId + ":" + driver);
        return next;
    }
    core::Result<void> unbindDriver(const core::Device& device) override {
        moduleCalls.push_back("unbind:" + device.nativeId);
        return next;
    }
    core::Result<std::vector<core::DisabledDeviceEntry>> listDisabledDevices() override {
        return disabledEntries;
    }
    core::Result<std::vector<core::SnapshotMeta>> snapshotList() override {
        ++listCalls;
        return snapshotMetas;
    }
    core::Result<std::string> snapshotCreate(const std::string& label) override {
        snapshotCalls.push_back("create:" + label);
        return nextCreate;
    }
    core::Result<core::RestoreOutcome> snapshotRestore(const std::string& id) override {
        snapshotCalls.push_back("restore:" + id);
        return nextRestore;
    }
    core::Result<void> snapshotDelete(const std::string& id) override {
        snapshotCalls.push_back("delete:" + id);
        return next;
    }
    // Records the live-state form as "diff:<base>:<live>" so a test can tell a
    // restore preview from a snapshot-to-snapshot comparison.
    core::Result<core::SnapshotDiff> snapshotDiff(const std::string& baseId,
                                                  const std::string& targetId) override {
        snapshotCalls.push_back("diff:" + baseId + ":" + (targetId.empty() ? "live" : targetId));
        return nextDiff;
    }
    core::Result<core::KernelLogReply> readDeviceLogs(const std::string& nativeId,
                                                      const core::KernelLogQuery& query,
                                                      bool interactive) override {
        logCalls.push_back({nativeId, query, interactive});
        return nextKernelLog;
    }
    struct LogCall {
        std::string nativeId;
        core::KernelLogQuery query;
        bool interactive = true;
    };
    struct Call {
        std::string nativeId;
        bool enabled;
    };
    std::vector<Call> calls;
    std::vector<std::string> moduleCalls;
    std::vector<std::string> snapshotCalls;
    std::vector<LogCall> logCalls;
    // Counter, not a vector entry: snapshotList runs on facade worker threads
    // (refreshSnapshots), so recording must be data-race-free.
    std::atomic<int> listCalls{0};
    core::Result<void> next = {};
    core::Result<std::vector<core::DisabledDeviceEntry>> disabledEntries =
        std::vector<core::DisabledDeviceEntry>{};
    core::Result<std::vector<core::SnapshotMeta>> snapshotMetas = std::vector<core::SnapshotMeta>{};
    core::Result<std::string> nextCreate = std::string{"fake-snapshot-id"};
    core::Result<core::RestoreOutcome> nextRestore = core::RestoreOutcome{};
    core::Result<core::SnapshotDiff> nextDiff = core::SnapshotDiff{};
    core::Result<core::KernelLogReply> nextKernelLog = core::KernelLogReply{};
};

}  // namespace devmgr::test
