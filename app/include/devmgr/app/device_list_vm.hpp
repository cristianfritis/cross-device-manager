#pragma once
#include <atomic>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/ui_dispatcher.hpp"
#include "devmgr/core/criticality.hpp"
#include "devmgr/core/device_grouping.hpp"
#include "devmgr/core/models.hpp"
#include "devmgr/runtime/event_bus.hpp"

namespace devmgr::app {

// Builds the FTXUI-facing row list (grouped/sorted by bus, filtered) and maps
// the selected row to a DeviceId. Subscribes to model deltas and rebuilds via
// the dispatcher, so all state mutation happens on the UI thread.
class DeviceListVM {
   public:
    DeviceListVM(ApplicationFacade& facade, runtime::EventBus& bus, IUiDispatcher& dispatcher);

    std::vector<std::string>& rowsRef() { return rows_; }
    const std::vector<std::string>& rowsRef() const { return rows_; }
    int& selectedRef() { return selected_; }
    void setFilter(std::string filter);
    const std::string& filter() const { return filter_; }
    core::DeviceView view() const { return view_; }
    void setView(core::DeviceView view);
    void toggleView();
    std::optional<core::DeviceId> selectedDeviceId() const;
    // True iff `row` is a non-device row (group header or feedback message, no
    // DeviceId behind it); false for device rows and out-of-range rows. Kept
    // compatible with existing list navigation.
    bool isHeader(int row) const;
    // True iff `row` is a collection-feedback message row ("(no devices)" or
    // "No devices match \"...\""), distinct from group headings.
    bool isMessage(int row) const;
    // Per-row device status for TUI semantic colouring (read-only; adds no
    // wording and changes no behaviour). Returns the status the row's Device
    // already carries; nullopt for group-header, "(no devices)" placeholder,
    // and out-of-range rows — exactly the rows isHeader()/selectedDeviceId()
    // treat as non-device. The role→colour mapping lives in the TUI, not here.
    std::optional<core::DeviceStatus> statusForRow(int row) const;
    // The canonical device name for `row` — the SAME string the row text and
    // the detail pane's "Name:" render, so no frontend re-derives a label and
    // GUI and TUI cannot drift apart (DESIGN.md §9). nullopt on the same
    // non-device rows as statusForRow().
    std::optional<std::string> nameForRow(int row) const;
    // Per-row criticality for the essential/important marker. Computed from the
    // guard's own facts, probed ONCE per snapshot refresh, so a marked row is
    // exactly a row the guard would refuse to disable. Ordinary (no marker)
    // whenever no prober is wired or the probe failed; nullopt on non-device
    // rows. The marker glyph and colour live in the frontend, not here.
    std::optional<core::Criticality> criticalityForRow(int row) const;
    // Tree metadata for hierarchical GUI/TUI rendering:
    // - depthForRow: 0 for group headers/top-level rows, 1+ for Connection children.
    // - groupHeadingForRow / groupCountForRow: populated on group header rows only.
    // - collapsedGroups: TUI fold/unfold state keyed by group heading.
    int depthForRow(int row) const;
    std::optional<std::string> groupHeadingForRow(int row) const;
    std::optional<std::size_t> groupCountForRow(int row) const;
    bool isGroupCollapsed(const std::string& heading) const;
    bool toggleGroupAtRow(int row);
    // Structured view of the current grouped snapshot (for hierarchical GUI
    // tree models and search result counters).
    const std::vector<core::DeviceGroup>& groups() const { return groups_; }
    const std::vector<core::Device>& snapshot() const { return snapshot_; }
    core::Criticality criticalityForDevice(const core::Device& device) const;
    std::size_t totalDeviceCount() const { return snapshot_.size(); }
    std::size_t matchedDeviceCount() const { return matchedCount_; }
    std::string countSummary() const;
    // Selects a device by stable DeviceId if currently visible in the flat rows.
    bool selectDeviceById(const core::DeviceId& id);
    // devmgrd's note, or empty while it is serving (backend-availability spec).
    // The device ROWS come from sysfs and are unaffected by the daemon, but the
    // disabled-state overlay and every mutation verb on this view are the
    // daemon's — so this view owes the user the note, and it reads it from the
    // facade's single instance rather than observing anything itself.
    std::vector<BackendNote> availabilityNotes() const;
    // The sentence that replaces this view's content when the running platform
    // has no device enumerator at all; nullopt otherwise.
    std::optional<std::string> unsupportedContent() const;
    // The banner sentence for this view: the shared text while degraded, "" when
    // healthy. The Devices view has no banner of its own otherwise, so an empty
    // string means both surfaces render no banner row at all.
    std::string banner() const;
    // Frontend hooks invoked at entry/exit of every rebuild() — the single
    // funnel for all row mutation (delta-triggered posts and setFilter alike).
    // Qt uses them for beginResetModel()/endResetModel(); the TUI leaves them
    // unset. Default-constructed hooks are no-ops. UI-thread only: set/clear
    // them on the same thread rebuild() runs on.
    void setRebuildHooks(std::function<void()> before, std::function<void()> after) {
        beforeRebuild_ = std::move(before);
        afterRebuild_ = std::move(after);
    }
    void rebuild();  // UI-thread: refresh snapshot if stale, filter, group, clamp selection

   private:
    void onModelChanged();   // EventBus handler — marshals one coalesced rebuild() via dispatcher
    void refreshSnapshot();  // UI-thread: re-copy the model and rebuild filter haystacks
    // The only two ways the parallel row vectors may be reset or given a
    // header/message row — see the definitions for why.
    void clearRows();
    void pushNonDeviceRow(std::string text, bool isMessageRow);
    void appendGroup(const core::DeviceGroup& group);
    // Re-resolves `keep` to its new row index (stable selection), falling back
    // to a nearby device row if the selected device disappeared.
    void restoreSelection(const std::optional<core::DeviceId>& keep);

    ApplicationFacade& facade_;
    IUiDispatcher& dispatcher_;
    std::string filter_;
    core::DeviceView view_ = core::DeviceView::Bus;
    std::vector<std::string> rows_;
    std::vector<std::optional<core::DeviceId>> rowIds_;  // nullopt == non-device row
    // Aligned 1:1 with rows_/rowIds_; nullopt for header/message rows.
    // Captured from the grouped Device during rebuild so statusForRow() is a
    // pure lookup (status only changes via a delta, which rebuilds anyway).
    std::vector<std::optional<core::DeviceStatus>> rowStatus_;
    // Same 1:1 alignment and same nullopt-on-non-device-rows rule as rowStatus_.
    std::vector<std::optional<std::string>> rowName_;
    std::vector<std::optional<core::Criticality>> rowCriticality_;
    std::vector<bool> rowIsMessage_;
    std::vector<int> rowDepth_;
    std::vector<std::optional<std::string>> rowGroupHeading_;
    std::vector<std::optional<std::size_t>> rowGroupCount_;
    std::vector<core::DeviceGroup> groups_;
    std::set<std::string> collapsedGroups_;
    std::size_t matchedCount_ = 0;
    // Model snapshot and pure search/grouping index cached on the UI thread so
    // filter keystrokes and view switches rebuild rows without re-copying the
    // model or re-indexing parent relationships.
    std::vector<core::Device> snapshot_;
    core::DeviceSnapshotIndex index_;
    // Probed alongside the snapshot, never per row and never per keystroke:
    // probing reads the filesystem, and a filter rebuild must stay cheap.
    // nullopt => no advisory facts available, so nothing is marked.
    std::optional<pal::CriticalityFacts> facts_;
    // false => snapshot_ is stale and the next rebuild() must re-fetch. Written
    // by onModelChanged() on publisher threads, claimed (exchange) on the UI
    // thread; a store(false) racing a rebuild's fetch is followed by that
    // event's own posted rebuild, so no invalidation is ever lost.
    std::atomic<bool> snapshotValid_{false};
    std::atomic<bool> rebuildQueued_{false};  // one dispatcher post per burst of deltas
    int selected_ = 0;
    std::function<void()> beforeRebuild_;
    std::function<void()> afterRebuild_;
    runtime::Subscription subAdded_;
    runtime::Subscription subRemoved_;
    runtime::Subscription subChanged_;
};

}  // namespace devmgr::app
