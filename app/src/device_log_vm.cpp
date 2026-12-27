#include "devmgr/app/device_log_vm.hpp"

#include <utility>

namespace devmgr::app {

DeviceLogVM::DeviceLogVM(ApplicationFacade& facade, IUiDispatcher& dispatcher)
    : facade_(facade), dispatcher_(dispatcher) {}

DeviceLogVM::~DeviceLogVM() {
    alive_->store(false);
    if (inFlight_.valid()) inFlight_.wait();
}

void DeviceLogVM::setOnChanged(std::function<void()> cb) {
    onChanged_ = std::move(cb);
}

void DeviceLogVM::waitForIdle() {
    if (inFlight_.valid()) inFlight_.wait();
}

void DeviceLogVM::clear() {
    deviceId_.reset();
    cursor_.reset();
    records_.clear();
    loading_ = false;
    kernelLost_ = false;
    clientLimitHit_ = false;
    keySetTruncated_ = false;
    truncated_ = false;
    errorText_.clear();
    if (onChanged_) onChanged_();
}

void DeviceLogVM::loadOrRefresh(const core::DeviceId& id, bool interactive) {
    const bool sameDevice = deviceId_.has_value() && *deviceId_ == id;
    if (!sameDevice) {
        deviceId_ = id;
        cursor_.reset();
        records_.clear();
        kernelLost_ = false;
        clientLimitHit_ = false;
        keySetTruncated_ = false;
        truncated_ = false;
    }
    errorText_.clear();
    loading_ = true;

    const bool incremental = sameDevice && cursor_.has_value();
    core::KernelLogQuery query;
    query.fromStart = !incremental;
    query.afterSeq = incremental ? *cursor_ : 0ULL;
    query.limit = core::kKernelLogDefaultLimit;

    if (onChanged_) onChanged_();

    if (inFlight_.valid()) inFlight_.wait();
    auto alive = alive_;
    inFlight_ = std::async(std::launch::async, [this, alive, id, query, interactive, incremental] {
        auto result = facade_.readDeviceLogsSync(id, query, interactive);
        dispatcher_.post([this, alive, id, incremental, res = std::move(result)]() mutable {
            if (!alive->load()) return;
            applyReply(id, incremental, std::move(res));
        });
    });
}

void DeviceLogVM::applyReply(const core::DeviceId& id, bool wasIncremental,
                             core::Result<core::KernelLogReply> reply) {
    // Drop stale response if the user switched devices while reading.
    if (!deviceId_ || *deviceId_ != id) return;
    loading_ = false;
    if (!reply) {
        errorText_ = reply.error().message.empty() ? "Unable to read kernel logs for this device."
                                                   : reply.error().message;
        if (onChanged_) onChanged_();
        return;
    }
    errorText_.clear();
    if (!wasIncremental) {
        records_.clear();
        kernelLost_ = reply->meta.lost;
        clientLimitHit_ = false;
    } else if (reply->meta.lost) {
        kernelLost_ = true;
    }
    keySetTruncated_ = reply->meta.keySetTruncated;
    truncated_ = reply->meta.truncated;
    if (reply->meta.nextSeq.has_value()) cursor_ = *reply->meta.nextSeq;

    core::appendKernelLogBuffer(records_, reply->records, clientLimitHit_,
                                core::kKernelLogClientBufferLimit);
    if (onChanged_) onChanged_();
}

std::vector<std::string> DeviceLogVM::displayLines() const {
    std::vector<std::string> out;
    out.emplace_back(core::kKernelLogScopeSentence);
    out.emplace_back("");
    if (loading_ && records_.empty()) {
        out.emplace_back("Loading kernel log...");
        return out;
    }
    if (!errorText_.empty()) {
        out.push_back("Error: " + errorText_);
        return out;
    }
    if (kernelLost_) {
        out.emplace_back("Note: kernel ring buffer overwrote some records before they were read.");
    }
    if (clientLimitHit_) {
        out.emplace_back(core::kKernelLogClientCapNote);
    }
    if (keySetTruncated_) {
        out.emplace_back(
            "Note: device sysfs subtree hit safety cap; some child keys may be omitted.");
    }
    if (truncated_) {
        out.emplace_back("Note: more matching records exist; press Refresh to fetch more.");
    }
    if (records_.empty()) {
        out.emplace_back("(no matching kernel log records in current ring buffer)");
        return out;
    }
    if (out.size() > 2) out.emplace_back("");
    for (const auto& r : records_) {
        out.push_back(core::formatKernelLogRecord(r));
    }
    return out;
}

}  // namespace devmgr::app
