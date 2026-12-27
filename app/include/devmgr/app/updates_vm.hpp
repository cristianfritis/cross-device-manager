#pragma once
#include <atomic>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/backend_status_vm.hpp"
#include "devmgr/app/detail_document.hpp"
#include "devmgr/app/ui_dispatcher.hpp"
#include "devmgr/core/events.hpp"
#include "devmgr/core/update_models.hpp"
#include "devmgr/runtime/event_bus.hpp"

namespace devmgr::app {

// Per-row update state for TUI semantic colouring (design decision 1a).
// Available: the candidate offers a newer version. UpToDate: no candidate
// version. Error: the row's provider failed to enumerate or is unavailable
// (availability/refresh error) — the whole provider's rows are then suspect.
enum class UpdateRowState { Available, UpToDate, Error };

// Toolkit-agnostic Updates view model (spec §8.3): row/detail/banner
// formatting single-source here (V3, byte-frozen parity T11/T12), durable
// DeviceRequest banner (spec §9), coalesced refresh/rebuild through the
// dispatcher, ModulesVM alive-token teardown contract verbatim.
class UpdatesVM {
   public:
    UpdatesVM(ApplicationFacade& facade, runtime::EventBus& bus, IUiDispatcher& dispatcher);
    // UI-thread destroy; alive-token handshake (ModulesVM contract verbatim).
    ~UpdatesVM();

    // Holds references + Subscriptions: neither copyable nor movable.
    UpdatesVM(const UpdatesVM&) = delete;
    UpdatesVM& operator=(const UpdatesVM&) = delete;
    UpdatesVM(UpdatesVM&&) = delete;
    UpdatesVM& operator=(UpdatesVM&&) = delete;

    // Structured grouped row representation shared between the TUI list and
    // the GUI multi-column collapsible tree. Separates available updates,
    // installed firmware inventory, and DKMS modules cleanly.
    struct UpdateRowData {
        bool isGroupHeader = false;
        bool isMessage = false;
        std::string groupHeading;
        std::size_t groupCount = 0;
        std::string component;
        std::string provider;
        std::string versionText;
        std::string statusText;
        std::optional<UpdateRowState> state;
        std::optional<std::pair<std::size_t, std::size_t>> ref;
    };

    std::vector<std::string>& rowsRef() { return rows_; }
    int& selectedRef() { return selected_; }
    const std::vector<UpdateRowData>& structuredRows() const { return rowData_; }
    bool isHeader(int row) const;
    void rebuild();  // UI thread: snapshot → rows
    // One muted, non-selectable header row naming the columns (R5). Built from
    // the row formatter's own widths so header and rows cannot drift apart; it
    // is NOT a list entry, so it can never take the cursor.
    std::string columnHeader() const;
    // Compact column header and row renderer for narrow terminals (e.g. 80x24)
    // that prioritizes Component + Status over Src/Version so important states
    // never truncate behind secondary columns.
    std::string compactColumnHeader(std::size_t interiorCols) const;
    std::string compactRow(int row, std::size_t interiorCols) const;
    std::string banner() const;  // availability + version + reboot marker + Secure Boot
    // Degraded update providers, in backend order; empty when every provider is
    // serving. Both surfaces render notes[i].text verbatim (the parity contract)
    // and put notes[i].diagnostic behind a disclosure — never in the sentence.
    std::vector<BackendNote> availabilityNotes() const;
    // The sentence that replaces this view's content when the running platform
    // implements no update provider at all; nullopt otherwise.
    std::optional<std::string> unsupportedContent() const;
    std::string requestBanner() const;  // "" when none; DURABLE until dismiss (spec §9)
    void dismissRequest();
    std::optional<std::string> selectedCandidateId() const;
    DetailDocument detailDocument() const;
    std::vector<std::string> detailLines() const;  // selected candidate: facts + releases
    struct InstallArgs {
        std::string providerId, candidateId;
        core::ReleaseRef release;
        std::string confirmText;  // version delta + needs-reboot warn + duration (spec §9)
    };
    std::optional<InstallArgs> selectedInstall() const;  // nullopt ⇔ verb disabled (V1 gate)
    // Per-row update state for TUI colouring (read-only; no wording change).
    // nullopt for the placeholder / out-of-range rows. Resolved from the same
    // provider snapshot the row was built from, so colour and row agree.
    std::optional<UpdateRowState> stateForRow(int row) const;
    void setRebuildHooks(std::function<void()> before, std::function<void()> after);
    std::string installProgressText() const;  // "" when idle
    bool installInProgress() const;
    std::string installingCandidateId() const;

   private:
    void queueRebuild();  // UpdatesRefreshedEvent → coalesced dispatcher post
    void queueRefresh();  // UpdatesChangedEvent → coalesced facade_.refreshUpdates()
    void postWake();      // no-op post: wakes the UI loop to repaint
    // EventBus handlers (run on publisher threads; mutate under textMutex_).
    void onRequest(const core::UpdateRequestEvent& e);
    void onProgress(const core::TaskProgressEvent& e);
    void onCompleted(const core::TaskCompletedEvent& e);
    // Selected row's candidate, nullptr for the placeholder row; and its
    // stable identity for selection restore across rebuilds.
    const core::UpdateCandidate* selectedCandidate() const;
    std::optional<std::pair<std::string, std::string>> selectedKey() const;
    // Feeds each provider's availability to backendStatus_. Idempotent per
    // frame: the note is replaced every call, but the raw diagnostic reaches the
    // log only on a (backend, kind) transition, so calling it from the
    // per-frame banner path does not turn a missing provider into log spam.
    void observeAvailability(const std::vector<core::UpdateProviderState>& snapshot) const;

    ApplicationFacade& facade_;
    runtime::EventBus& bus_;
    IUiDispatcher& dispatcher_;
    std::vector<std::string> rows_;
    // Row → (provider idx, candidate idx) into snapshot_; nullopt == header/placeholder.
    std::vector<std::optional<std::pair<std::size_t, std::size_t>>> rowRefs_;
    std::vector<UpdateRowData> rowData_;
    std::vector<core::UpdateProviderState> snapshot_;
    std::vector<core::PendingAction> pending_;
    // Owns the translated sentence, the raw diagnostic, and the role for every
    // degraded provider (design D2). mutable because banner() is const and is
    // the per-frame read path; the type is internally mutex-guarded.
    // The facade's shared instance, not one of this VM's own: devmgrd's note is
    // written there by the facade and this view must not report a second,
    // independently-logged copy of it. This VM writes only its own providers.
    BackendStatusVM& backendStatus_;
    int selected_ = 0;
    std::atomic<bool> rebuildQueued_{false};
    std::atomic<bool> refreshQueued_{false};
    std::function<void()> beforeRebuild_;
    std::function<void()> afterRebuild_;
    // Future custody (ApplicationFacade::refreshUpdates contract): the worker
    // captures the facade, so every handle must be waited before the facade
    // dies. queueRefresh() waits the previous handle before starting the next
    // (coalescing bounds that to one in flight) and the dtor waits the last.
    std::future<void> lastRefresh_;
    // EventBus handlers run on publisher (facade worker) threads; the UI
    // thread reads these — guard both strings.
    mutable std::mutex textMutex_;
    std::string requestBanner_;
    std::string progressText_;
    std::string installingCandidateId_;
    // Last named progress stage of the in-flight install. fwupd sends
    // Percentage and Status in separate PropertiesChanged frames; a
    // percent-only frame decodes as stage "unknown" (fwupd::statusName(0)),
    // so the VM retains the last named stage instead of flashing "unknown"
    // (design "Risks": Phase 6 cosmetic carry-over). Guarded by textMutex_.
    std::string lastNamedStage_;
    runtime::Subscription subRefreshed_;
    runtime::Subscription subChanged_;
    runtime::Subscription subRequest_;
    runtime::Subscription subProgress_;
    runtime::Subscription subCompleted_;
    // Posted closures capture this token by value and no-op once false; the
    // destructor clears it first (ModulesVM i-2 contract: dtor and post()
    // execution serialize on the UI thread).
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

}  // namespace devmgr::app
