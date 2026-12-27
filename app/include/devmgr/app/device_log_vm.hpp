#pragma once
#include <atomic>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/ui_dispatcher.hpp"
#include "devmgr/core/kernel_log.hpp"
#include "devmgr/core/models.hpp"

namespace devmgr::app {

// Shared toolkit-free state for the per-device Kernel Log panel in GUI and TUI
// (S06 / diag-kmsg). Never triggers a read on startup — reads run strictly on
// demand when the user opens or refreshes the log. Enforces the 5000-record
// client display buffer cap separately from kernel ring-buffer loss.
class DeviceLogVM {
   public:
    DeviceLogVM(ApplicationFacade& facade, IUiDispatcher& dispatcher);
    ~DeviceLogVM();

    DeviceLogVM(const DeviceLogVM&) = delete;
    DeviceLogVM& operator=(const DeviceLogVM&) = delete;

    // Load initial log tail for `id` (or incremental Refresh when already open
    // on the same device and a cursor exists). Async via ApplicationFacade.
    void loadOrRefresh(const core::DeviceId& id, bool interactive = true);
    void clear();
    void waitForIdle();

    void setOnChanged(std::function<void()> cb);

    static std::string scopeNote() { return core::kKernelLogScopeSentence; }
    bool loading() const { return loading_; }
    const std::optional<core::DeviceId>& deviceId() const { return deviceId_; }
    const std::vector<core::KernelLogRecord>& records() const { return records_; }
    bool kernelLost() const { return kernelLost_; }
    bool clientLimitHit() const { return clientLimitHit_; }
    bool keySetTruncated() const { return keySetTruncated_; }
    const std::string& errorText() const { return errorText_; }

    // Pre-formatted lines (scope sentence, status/loss/cap notices, and
    // records) shared identically by GUI and TUI.
    std::vector<std::string> displayLines() const;

   private:
    void applyReply(const core::DeviceId& id, bool wasIncremental,
                    core::Result<core::KernelLogReply> reply);

    ApplicationFacade& facade_;
    IUiDispatcher& dispatcher_;
    std::function<void()> onChanged_;
    std::optional<core::DeviceId> deviceId_;
    std::optional<std::uint64_t> cursor_;
    std::vector<core::KernelLogRecord> records_;
    bool loading_ = false;
    bool kernelLost_ = false;
    bool clientLimitHit_ = false;
    bool keySetTruncated_ = false;
    bool truncated_ = false;
    std::string errorText_;
    std::future<void> inFlight_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

}  // namespace devmgr::app
