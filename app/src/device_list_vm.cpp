#include "devmgr/app/device_list_vm.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <utility>

#include "devmgr/core/device_grouping.hpp"
#include "devmgr/core/events.hpp"

namespace devmgr::app {

DeviceListVM::DeviceListVM(ApplicationFacade& facade, runtime::EventBus& bus,
                           IUiDispatcher& dispatcher)
    : facade_(facade), dispatcher_(dispatcher) {
    subAdded_ = bus.subscribe<core::DeviceAddedEvent>([this](const auto&) { onModelChanged(); });
    subRemoved_ =
        bus.subscribe<core::DeviceRemovedEvent>([this](const auto&) { onModelChanged(); });
    subChanged_ =
        bus.subscribe<core::DeviceChangedEvent>([this](const auto&) { onModelChanged(); });
}

void DeviceListVM::onModelChanged() {
    // Handler may run on a TaskScheduler worker or the hotplug timer thread.
    // Invalidate the snapshot first, then marshal the rebuild to the UI thread
    // — at most one queued rebuild per burst of deltas: the flag is cleared
    // before rebuild() runs, so a delta arriving mid-rebuild posts a fresh one.
    snapshotValid_.store(false);
    if (!rebuildQueued_.exchange(true)) {
        dispatcher_.post([this] {
            rebuildQueued_.store(false);
            rebuild();
        });
    }
}

void DeviceListVM::setFilter(std::string filter) {
    filter_ = std::move(filter);
    rebuild();  // called on the UI thread (Input.on_change); reuses the cached snapshot index
}

void DeviceListVM::setView(core::DeviceView view) {
    if (view_ == view) return;
    view_ = view;
    rebuild();  // UI-thread only; preserves filter_ and reuses the cached snapshot index
}

void DeviceListVM::toggleView() {
    setView(view_ == core::DeviceView::Bus ? core::DeviceView::Driver : core::DeviceView::Bus);
}

void DeviceListVM::refreshSnapshot() {
    snapshot_ = facade_.devices();
    // Probed and indexed here and nowhere else: this runs once per model
    // change, whereas rebuild() also runs on every filter keystroke and view
    // switch.
    facts_ = facade_.criticalityFacts();
    index_ = core::buildDeviceSnapshotIndex(snapshot_);
}

// The row vectors are parallel by contract — statusForRow/nameForRow/
// criticalityForRow/isMessage all index them with the same row number. Every
// append and every reset goes through these helpers so a new per-row vector
// cannot be half-wired and silently misalign the others.
void DeviceListVM::clearRows() {
    rows_.clear();
    rowIds_.clear();
    rowStatus_.clear();
    rowName_.clear();
    rowCriticality_.clear();
    rowIsMessage_.clear();
}

void DeviceListVM::pushNonDeviceRow(std::string text, bool isMessageRow) {
    rows_.push_back(std::move(text));
    rowIds_.emplace_back(std::nullopt);
    rowStatus_.emplace_back(std::nullopt);
    rowName_.emplace_back(std::nullopt);
    rowCriticality_.emplace_back(std::nullopt);
    rowIsMessage_.push_back(isMessageRow);
}

void DeviceListVM::appendGroup(const core::DeviceGroup& group) {
    if (group.rows.empty()) return;
    pushNonDeviceRow(core::groupHeadingRow(group.heading), /*isMessageRow=*/false);
    for (const auto& row : group.rows) {
        const core::Device& d = snapshot_[row.deviceIndex];
        rows_.push_back("  " + row.rowLabel);
        rowIds_.emplace_back(d.id);
        rowStatus_.emplace_back(d.status);
        // Canonical name stays unaffected by the Driver-only parent suffix.
        rowName_.emplace_back(row.canonicalName);
        // Pure policy over the facts probed with the snapshot — no filesystem
        // work here. Without facts nothing is marked, matching how the advisory
        // guard degrades to "allowed".
        rowCriticality_.emplace_back(facts_ ? core::classifyDevice(*facts_, d.nativeId)
                                            : core::Criticality::Ordinary);
        rowIsMessage_.push_back(false);
    }
}

void DeviceListVM::rebuild() {
    if (beforeRebuild_) beforeRebuild_();
    const std::optional<core::DeviceId> keep = selectedDeviceId();

    // Claim-then-fetch: exchange before copying so an invalidation racing this
    // fetch is observed by that event's own posted rebuild (see onModelChanged).
    if (!snapshotValid_.exchange(true)) refreshSnapshot();

    const auto groups = core::groupDevices(snapshot_, index_, view_, filter_);

    clearRows();
    for (const auto& group : groups) appendGroup(group);

    if (snapshot_.empty()) {
        // "(no devices)" takes precedence over a filter on a genuinely empty
        // completed snapshot, and is withheld while the daemon overlay is
        // degraded (docs/DESIGN.md §6.1).
        if (!facade_.daemonAvailability()) pushNonDeviceRow("(no devices)", /*isMessageRow=*/true);
    } else if (rows_.empty()) {
        // Readable nonempty inventory with no visible matches after grouping —
        // shown in both healthy and degraded postures alongside any banner.
        pushNonDeviceRow(core::noDevicesMatchText(filter_), /*isMessageRow=*/true);
    }
    restoreSelection(keep);
    if (afterRebuild_) afterRebuild_();
}

std::vector<BackendNote> DeviceListVM::availabilityNotes() const {
    const auto note = facade_.backendStatus().noteFor(core::BackendId::Devmgrd);
    if (!note) return {};
    return {*note};
}

// The device list's one source is the enumerator. A platform with no enumerator
// has no devices to show and no way to get any, so the sentence replaces the
// list; the disabled-state overlay being unavailable is a different, lesser
// fact that leaves the rows intact and is explained by the banner.
std::optional<std::string> DeviceListVM::unsupportedContent() const {
    return unsupportedViewText(core::BackendId::Devmgrd, !facade_.capabilities().deviceEnumeration);
}

std::string DeviceListVM::banner() const {
    const auto notes = availabilityNotes();
    return notes.empty() ? std::string{} : notes.front().text;
}

namespace {

int nearestDeviceRow(const std::vector<std::optional<core::DeviceId>>& rowIds, int target) {
    int best = -1;
    int bestDist = static_cast<int>(rowIds.size()) + 1;
    for (int i = 0; std::cmp_less(i, rowIds.size()); ++i) {
        if (!rowIds[static_cast<std::size_t>(i)].has_value()) continue;
        const int dist = std::abs(i - target);
        const bool closer = dist < bestDist;
        const bool tieForward = dist == bestDist && i >= target && best < target;
        if (closer || tieForward) {
            best = i;
            bestDist = dist;
        }
    }
    return best >= 0 ? best : 0;
}

}  // namespace

void DeviceListVM::restoreSelection(const std::optional<core::DeviceId>& keep) {
    if (rows_.empty()) {
        selected_ = 0;
        return;
    }
    const int clamped = std::clamp(selected_, 0, static_cast<int>(rows_.size()) - 1);
    if (!keep) {
        selected_ = clamped;
        return;
    }
    if (const auto it = std::ranges::find(rowIds_, keep); it != rowIds_.end()) {
        selected_ = static_cast<int>(std::distance(rowIds_.begin(), it));
        return;
    }
    // Selected device disappeared (omitted USB parent or filtered out):
    // pick the nearest real visible device row rather than a header or
    // feedback message.
    selected_ = nearestDeviceRow(rowIds_, clamped);
}

std::optional<core::DeviceId> DeviceListVM::selectedDeviceId() const {
    if (selected_ < 0 || std::cmp_greater_equal(selected_, rowIds_.size())) return std::nullopt;
    return rowIds_[static_cast<std::size_t>(selected_)];
}

bool DeviceListVM::isHeader(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowIds_.size())) return false;
    return !rowIds_[static_cast<std::size_t>(row)].has_value();
}

bool DeviceListVM::isMessage(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowIsMessage_.size())) return false;
    return rowIsMessage_[static_cast<std::size_t>(row)];
}

std::optional<core::DeviceStatus> DeviceListVM::statusForRow(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowStatus_.size())) return std::nullopt;
    return rowStatus_[static_cast<std::size_t>(row)];
}

std::optional<std::string> DeviceListVM::nameForRow(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowName_.size())) return std::nullopt;
    return rowName_[static_cast<std::size_t>(row)];
}

std::optional<core::Criticality> DeviceListVM::criticalityForRow(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowCriticality_.size())) return std::nullopt;
    return rowCriticality_[static_cast<std::size_t>(row)];
}

}  // namespace devmgr::app
