#pragma once
#include <atomic>  // CONTROLLER AMENDMENT (D-4): rebuildQueued_ is std::atomic<bool>
#include <functional>
#include <future>
#include <map>
#include <memory>  // FIX ROUND 1 (i-2): alive_ token is a std::shared_ptr<std::atomic<bool>>
#include <optional>
#include <string>
#include <vector>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/detail_document.hpp"
#include "devmgr/app/status_line_vm.hpp"  // StatusSeverity
#include "devmgr/app/ui_dispatcher.hpp"
#include "devmgr/core/criticality.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"

namespace devmgr::app {

// Per-row module signature state for TUI semantic colouring (design decision
// 1a): the state ModulesVM already computes into its signature column.
// Undetermined covers both "?" (could not classify) and the async-pending "…"
// cell. Blacklist is a modprobe.d fact fetched only for the detail pane
// (facade_.modprobeDetail), not held per row, so it stays a detail signal.
enum class ModuleSignature { Signed, Unsigned, Undetermined };

// A banner's words and its valence, produced together by the ViewModel that
// owns both (design D6). The render path previously recovered the valence by
// searching the rendered string for a phrase, which meant rewording a banner
// silently recoloured it — the same reverse-engineering of state from
// presentation that docs/DESIGN.md §11 lists as an anti-pattern and that the
// per-row state seam already outlawed for rows.
struct BannerLine {
    std::string text;
    StatusSeverity severity = StatusSeverity::Info;
};

// Toolkit-agnostic Modules view model: filtered rows over listModules(), a
// selected module, an async-filled signature column (spec §7.1 perf note),
// and a Secure Boot/lockdown banner. Subscribes ModulesChangedEvent and
// rebuilds via the dispatcher (UI thread only, like DeviceListVM).
class ModulesVM {
   public:
    ModulesVM(ApplicationFacade& facade, runtime::EventBus& bus, runtime::TaskScheduler& scheduler,
              IUiDispatcher& dispatcher);
    // Waits on the in-flight signature fill (future custody). Contract:
    // destroy on the UI thread — the same thread that drains dispatcher
    // posts; the dtor's unlocked alive_-token handshake relies on that
    // serialization (see the dtor note in the .cpp).
    ~ModulesVM();

    // Structured per-row cells for multi-column views (GUI QTreeView table)
    // so frontends never parse formatted row text.
    struct ModuleRowData {
        std::string name;
        std::string signedText;
        long refCount = 0;
        std::uint64_t sizeBytes = 0;
        std::string sizeText;
        std::string usedBy;
        core::Criticality criticality = core::Criticality::Ordinary;
    };

    // The TUI reveals overflowing names inside this cell, never across Signed.
    static constexpr int kNameCols = 28;
    std::vector<std::string>& rowsRef() { return rows_; }
    int& selectedRef() { return selected_; }
    void setFilter(std::string filter);
    const std::string& filter() const { return filter_; }
    std::optional<std::string> selectedModule() const;
    std::optional<ModuleRowData> moduleRowData(int row) const;
    std::size_t totalModuleCount() const { return snapshot_.size(); }
    std::string countSummary() const;
    // Per-row signature state for TUI colouring (read-only; no wording change).
    // nullopt for the placeholder and out-of-range rows. Reads the same
    // signature cell the row already shows, so colour and text never disagree.
    std::optional<ModuleSignature> signedForRow(int row) const;
    // Per-row criticality for the essential/important marker. Reads the same
    // refcount and holders the row already shows, plus the curated essential
    // list, so the marker cannot contradict the row's own numbers. nullopt for
    // the placeholder and out-of-range rows.
    std::optional<core::Criticality> criticalityForRow(int row) const;
    DetailDocument detailDocument() const;
    std::vector<std::string> detailLines() const;  // selected module deep info
    // One muted, non-selectable header row naming the columns (R5). Built from
    // the row formatter's own widths so header and rows cannot drift apart; it
    // is NOT a list entry, so it can never take the cursor.
    std::string columnHeader() const;
    std::string banner() const;  // == bannerLine().text
    // The banner's words and its valence, decided together from one read of the
    // system posture (design D6). A surface renders `.text` and colours by
    // `.severity`; it never searches the string to decide how loud to be, so
    // rewording the banner cannot silently recolour it.
    BannerLine bannerLine() const;
    // devmgrd's note, or empty while it is serving. The module LIST is read
    // locally, but every verb on this view (load/unload) is the daemon's, so
    // the view carries the note — read from the facade's single instance.
    std::vector<BackendNote> availabilityNotes() const;
    // The sentence that replaces this view's content when the running platform
    // implements none of its sources; nullopt otherwise. Public so a surface can
    // ask whether the region is an explanation rather than a list.
    std::optional<std::string> unsupportedContent() const;
    void setRebuildHooks(std::function<void()> before, std::function<void()> after);
    void rebuild();  // UI thread: snapshot + rows
    // Async: fills the signature cache for names not yet cached, then posts a
    // rebuild. Returns a waitable handle (tests); the dtor also waits on it.
    std::shared_future<void> fillSignatures();

   private:
    void onModulesChanged();  // EventBus handler → coalesced dispatcher post
    // The one place that decides which "nothing here" an empty list is.
    void pushEmptyStateRow();

    ApplicationFacade& facade_;
    runtime::EventBus& bus_;
    runtime::TaskScheduler& scheduler_;
    IUiDispatcher& dispatcher_;
    std::string filter_;
    std::vector<std::string> rows_;
    std::vector<std::optional<std::string>> rowNames_;  // nullopt == placeholder row
    std::vector<std::optional<ModuleRowData>> rowData_;
    std::vector<core::LoadedModule> snapshot_;
    std::map<std::string, std::string> signatureCell_;  // name -> "yes (…)" | "NO" | "…"
    std::atomic<bool> rebuildQueued_{false};
    int selected_ = 0;
    std::function<void()> beforeRebuild_;
    std::function<void()> afterRebuild_;
    std::shared_future<void> sigFill_;
    runtime::Subscription subModules_;
    // FIX ROUND 1 (i-2): posted closures capture this token by value and no-op
    // if it reads false. The destructor clears it before waiting, so a
    // dispatcher post that outlives destruction (queuing dispatchers in
    // T11/T12) never touches a dead VM. Kept alive by the closures' own
    // shared_ptr copies even after this object is destroyed.
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

}  // namespace devmgr::app
