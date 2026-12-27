#pragma once
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <vector>

#include <QMainWindow>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_detail_vm.hpp"
#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/app/device_log_vm.hpp"
#include "devmgr/app/modules_vm.hpp"
#include "devmgr/app/snapshots_vm.hpp"
#include "devmgr/app/status_line_vm.hpp"
#include "devmgr/app/updates_vm.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "gui/src/device_list_model.hpp"
#include "gui/src/module_list_model.hpp"
#include "gui/src/qt_ui_dispatcher.hpp"
#include "gui/src/snapshot_list_model.hpp"
#include "gui/src/update_list_model.hpp"

class QAction;
class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QListView;
class QShowEvent;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTextEdit;
class QToolBar;
class QToolButton;
class QTreeView;
class QTreeWidget;

namespace devmgr::gui {

// Strict-parity main window: a QTabWidget central (Devices | Modules |
// Updates | Snapshots). The Devices page keeps the Phase 3 spec shape (filter
// box + grouped device list left, key/value detail pane right); the Modules
// page mirrors the T11 TUI screen (Secure Boot banner + filter + fixed-column
// module list left, module detail pane right); the Updates page mirrors the
// T11 TUI Updates screen (availability/reboot/Secure Boot banner + durable
// request banner + fixed-column update list left, update detail pane right);
// the Snapshots page mirrors the Phase 7 TUI Snapshots screen (counts banner +
// fixed-column snapshot list left, snapshot detail pane right).
// The shared ViewModels remain the source of truth; widgets mirror them. All
// Devices/Modules commands are injected through Actions so the composition
// root keeps owning future custody; Updates and Snapshots commands call the
// facade directly and this window keeps its own future custody (pending_,
// drained in the destructor) — the drain-before-teardown contract in
// tui/src/tui_app.cpp applies identically to the GUI root either way.
class MainWindow final : public QMainWindow {
    Q_OBJECT
   public:
    // Injected command callbacks plus modal seams. confirm/textInput/confirmQuit
    // empty ({}) fall back to the real QMessageBox / QInputDialog; tests inject
    // deterministic answers instead.
    struct Actions {
        std::function<void()> onRefresh;
        std::function<void(const core::DeviceId&, bool)> onSetEnabled;
        std::function<void(const std::string&)> onLoadModule;
        std::function<void(const std::string&)> onUnloadModule;
        std::function<void(const core::DeviceId&, const std::string&)> onBindDriver;
        std::function<void(const core::DeviceId&)> onUnbindDriver;
        std::function<bool(const QString&)> confirm;                       // {} => QMessageBox
        std::function<QString(const QString&, const QString&)> textInput;  // {} => QInputDialog
        std::function<bool(const QString&)> confirmQuit;  // {} => QMessageBox (close guard)
    };

    MainWindow(app::ApplicationFacade& facade, app::DeviceListVM& listVm,
               app::DeviceDetailVM& detailVm, app::StatusLineVM& statusVm,
               app::ModulesVM& modulesVm, app::UpdatesVM& updatesVm, app::SnapshotsVM& snapshotsVm,
               QtUiDispatcher& dispatcher, runtime::EventBus& bus, Actions actions,
               QWidget* parent = nullptr);
    ~MainWindow() override;

    // Test accessors (offscreen tests drive/inspect the real widgets).
    QTreeView* listView() const { return listView_; }
    QTreeWidget* detailTree() const { return detailTree_; }
    QStackedWidget* devicesDetailStack() const { return devicesDetailStack_; }
    QToolButton* deviceLogButton() const { return deviceLogButton_; }
    QToolButton* refreshDeviceLogButton() const { return refreshDeviceLogButton_; }
    QTextEdit* deviceLogView() const { return deviceLogView_; }
    QLineEdit* filterEdit() const { return filterEdit_; }
    QComboBox* viewCombo() const { return viewCombo_; }
    QLabel* devicesCountLabel() const { return devicesCountLabel_; }
    QAction* refreshAction() const { return refreshAction_; }
    QAction* toggleAction() const { return toggleAction_; }
    QTabWidget* tabs() const { return tabs_; }
    // The one toolbar. Tests read its ordered action list to assert which verbs
    // the active tab shows, in what order, and that no separator is orphaned.
    QToolBar* toolbar() const { return toolbar_; }
    QTreeView* modulesView() const { return modulesView_; }
    QTreeWidget* moduleDetailTree() const { return moduleDetailTree_; }
    QLineEdit* moduleFilterEdit() const { return moduleFilterEdit_; }
    QLabel* modulesCountLabel() const { return modulesCountLabel_; }
    QLabel* bannerLabel() const { return bannerLabel_; }
    QAction* loadModuleAction() const { return loadModuleAction_; }
    QAction* unloadModuleAction() const { return unloadModuleAction_; }
    QAction* unbindAction() const { return unbindAction_; }
    QAction* bindAction() const { return bindAction_; }
    QTreeView* updatesView() const { return updatesView_; }
    QTreeWidget* updatesDetailTree() const { return updatesDetailTree_; }
    QLabel* updatesBannerLabel() const { return updatesBannerLabel_; }
    // Disclosure for the raw backend diagnostic, and the region it reveals.
    // Both render only while a backend is degraded (backend-availability spec).
    QToolButton* updatesDetailsButton() const { return updatesDetailsButton_; }
    QLabel* updatesDiagnosticLabel() const { return updatesDiagnosticLabel_; }
    QLabel* requestBannerLabel() const { return requestBannerLabel_; }
    QAction* installUpdateAction() const { return installUpdateAction_; }
    QAction* refreshUpdatesAction() const { return refreshUpdatesAction_; }
    QAction* dismissRequestAction() const { return dismissRequestAction_; }
    QListView* snapshotsView() const { return snapshotsView_; }
    QTreeWidget* snapshotsDetailTree() const { return snapshotsDetailTree_; }
    QLabel* snapshotsBannerLabel() const { return snapshotsBannerLabel_; }
    QLabel* snapshotScopeLabel() const { return snapshotScopeLabel_; }
    // The Snapshots page's own disclosure for the devmgrd diagnostic (§13),
    // shaped exactly like the Updates one above.
    QToolButton* snapshotsDetailsButton() const { return snapshotsDetailsButton_; }
    QLabel* snapshotsDiagnosticLabel() const { return snapshotsDiagnosticLabel_; }
    QAction* createSnapshotAction() const { return createSnapshotAction_; }
    QAction* restoreSnapshotAction() const { return restoreSnapshotAction_; }
    QAction* deleteSnapshotAction() const { return deleteSnapshotAction_; }
    QAction* diffSnapshotAction() const { return diffSnapshotAction_; }
    QAction* historySnapshotAction() const { return historySnapshotAction_; }
    QLineEdit* snapshotFilterEdit() const { return snapshotFilterEdit_; }
    QTextEdit* snapshotDiffView() const { return snapshotDiffView_; }
    QLabel* snapshotGuidanceLabel() const { return snapshotGuidanceLabel_; }
    // Devices and Modules read devmgrd too, so they owe the same note and the
    // same keyboard-reachable diagnostic the other two pages carry (§14 F1/F2).
    QLabel* devicesBannerLabel() const { return devicesBannerLabel_; }
    QToolButton* devicesDetailsButton() const { return devicesDetailsButton_; }
    QLabel* devicesDiagnosticLabel() const { return devicesDiagnosticLabel_; }
    QToolButton* modulesDetailsButton() const { return modulesDetailsButton_; }
    QLabel* modulesDiagnosticLabel() const { return modulesDiagnosticLabel_; }
    QSplitter* devicesSplitter() const { return devicesSplitter_; }
    QSplitter* modulesSplitter() const { return modulesSplitter_; }
    QSplitter* updatesSplitter() const { return updatesSplitter_; }
    QSplitter* snapshotsSplitter() const { return snapshotsSplitter_; }
    QAction* copyDeviceIdentityAction() const { return copyDeviceIdentityAction_; }
    QAction* copyDetailValueAction(int tab) const;

   protected:
    void closeEvent(QCloseEvent* event) override;  // spec §5.5 quit guard: installActive()
    void showEvent(QShowEvent* event) override;    // one-shot initial splitter sizing

   private:
    bool askConfirm(const QString& prompt, const QString& acceptVerb = {});
    void syncSelectionFromVm();  // after modelReset: VM re-resolved by DeviceId
    void syncUpdatesSelectionFromVm();
    void updateDevicesCountLabel();
    void updateModulesCountLabel();
    void updateDetailPane();
    void updateDeviceLogPane();
    void updateModuleDetailPane();
    void updateUpdatesDetailPane();
    void updateSnapshotsDetailPane();
    void updateStatusBar();
    // The single owner of every toolbar action's presentation: visibility,
    // enablement, dynamic text and tooltip. Runs on tab change, selection
    // change, model reset, backend-availability change, and operation
    // start/completion — nothing else may set those four properties.
    void updateActionPresentation();
    // A verb owned by another tab is absent, not greyed (DESIGN.md §5.3), so
    // `disabled` keeps its one meaning: applies here, cannot run right now.
    void applyTabVisibility(int tab);
    // A separator is visible only between two visible actions, which hides the
    // leading, trailing, and doubled cases without knowing the active tab.
    void updateToolbarSeparators();
    void updateDeviceVerbEnablement(bool daemonUp, const QString& blockedReason);
    static void gateOnDaemon(QAction* action, bool enabled, bool daemonUp,
                             const QString& blockedReason);
    void updateUpdatesBannerLabel();      // banner() text + role weight/glyph + disclosure
    void updateAvailabilityDisclosure();  // diagnostic region text + visibility
    void updateRequestBannerLabel();      // requestBanner() text + visibility
    void updateSnapshotsBannerLabel();    // counts banner text + visibility (B4)
    void updateSnapshotsDisclosure();     // devmgrd diagnostic region text + visibility
    void updateDevicesBannerLabel();      // devmgrd note on Devices (§14 F1)
    void updateDevicesDisclosure();
    void updateModulesBannerLabel();  // bannerLine() text + role weight/glyph (§14 F2)
    void updateModulesDisclosure();
    void configureDetailTree(QTreeWidget* tree, QAction*& copyActionOut, bool includeDeviceIdCopy);
    void updateDetailCopyAction(QTreeWidget* tree, QAction* copyAction);
    void copySelectedDetailValue(QTreeWidget* tree);
    void copySelectedDeviceIdentity();
    void showCopyStatus(const QString& message);
    void applyInitialSplitterSizes();

    // One availability banner row: the sentence, a keyboard-reachable `Details`
    // disclosure at the trailing edge, and the region it reveals underneath.
    // Four pages need exactly these three widgets wired exactly this way, and
    // hand-rolling them per page is what let the Modules banner ship with no
    // glyph, no weight and no disclosure at all (§14 F2) — so they are built in
    // one place instead.
    struct AvailabilityBanner {
        QWidget* row = nullptr;
        QLabel* label = nullptr;
        QToolButton* details = nullptr;
        QLabel* diagnostic = nullptr;
    };
    AvailabilityBanner makeAvailabilityBanner();
    void pruneAndPushPending(std::future<void> f);  // this window's own future custody

    struct DetailPanel {
        QWidget* container = nullptr;
        QWidget* header = nullptr;
        QLabel* title = nullptr;
        QLabel* badges = nullptr;
        QTreeWidget* tree = nullptr;
    };
    DetailPanel makeDetailPanel(QAction*& copyActionOut, bool includeDeviceIdCopy);

    app::ApplicationFacade& facade_;
    app::DeviceListVM& listVm_;
    app::DeviceDetailVM& detailVm_;
    app::StatusLineVM& statusVm_;
    app::ModulesVM& modulesVm_;
    app::UpdatesVM& updatesVm_;
    app::SnapshotsVM& snapshotsVm_;
    app::DeviceLogVM deviceLogVm_;
    runtime::EventBus& bus_;
    Actions actions_;
    QToolBar* toolbar_ = nullptr;       // one stable toolbar; contents follow the tab
    DeviceListModel* model_ = nullptr;  // Qt-parented to this window
    QTreeView* listView_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QComboBox* viewCombo_ = nullptr;
    QLabel* devicesCountLabel_ = nullptr;
    DetailPanel devicesDetail_;
    QTreeWidget* detailTree_ = nullptr;
    QWidget* deviceLogBar_ = nullptr;
    QToolButton* deviceLogButton_ = nullptr;
    QToolButton* refreshDeviceLogButton_ = nullptr;
    QLabel* deviceLogHeaderLabel_ = nullptr;
    QTextEdit* deviceLogView_ = nullptr;
    QStackedWidget* devicesDetailStack_ = nullptr;
    bool deviceLogOpen_ = false;
    std::optional<core::DeviceId> deviceLogForId_;
    QAction* refreshAction_ = nullptr;
    QAction* toggleAction_ = nullptr;
    ModuleListModel* moduleModel_ = nullptr;  // Qt-parented to this window
    QTabWidget* tabs_ = nullptr;
    QTreeView* modulesView_ = nullptr;
    QLineEdit* moduleFilterEdit_ = nullptr;
    QLabel* modulesCountLabel_ = nullptr;
    QLabel* bannerLabel_ = nullptr;
    DetailPanel modulesDetail_;
    QTreeWidget* moduleDetailTree_ = nullptr;
    QAction* loadModuleAction_ = nullptr;
    QAction* unloadModuleAction_ = nullptr;
    QAction* unbindAction_ = nullptr;
    QAction* bindAction_ = nullptr;
    UpdateListModel* updateModel_ = nullptr;  // Qt-parented to this window
    QTreeView* updatesView_ = nullptr;
    DetailPanel updatesDetail_;
    QTreeWidget* updatesDetailTree_ = nullptr;
    QLabel* updatesBannerLabel_ = nullptr;
    QToolButton* updatesDetailsButton_ = nullptr;
    QLabel* updatesDiagnosticLabel_ = nullptr;
    QLabel* requestBannerLabel_ = nullptr;
    QAction* installUpdateAction_ = nullptr;
    QAction* refreshUpdatesAction_ = nullptr;
    QAction* dismissRequestAction_ = nullptr;
    SnapshotListModel* snapshotModel_ = nullptr;  // Qt-parented to this window
    QListView* snapshotsView_ = nullptr;
    QLabel* snapshotScopeLabel_ = nullptr;
    DetailPanel snapshotsDetail_;
    QTreeWidget* snapshotsDetailTree_ = nullptr;
    QLabel* snapshotsBannerLabel_ = nullptr;
    QToolButton* snapshotsDetailsButton_ = nullptr;
    QLabel* snapshotsDiagnosticLabel_ = nullptr;
    QLabel* devicesBannerLabel_ = nullptr;
    QWidget* devicesBannerRow_ = nullptr;
    QToolButton* devicesDetailsButton_ = nullptr;
    QLabel* devicesDiagnosticLabel_ = nullptr;
    QWidget* modulesBannerRow_ = nullptr;
    QToolButton* modulesDetailsButton_ = nullptr;
    QLabel* modulesDiagnosticLabel_ = nullptr;
    QWidget* updatesBannerRow_ = nullptr;
    QWidget* snapshotsBannerRow_ = nullptr;
    QSplitter* devicesSplitter_ = nullptr;
    QSplitter* modulesSplitter_ = nullptr;
    QSplitter* updatesSplitter_ = nullptr;
    QSplitter* snapshotsSplitter_ = nullptr;
    bool initialSplittersApplied_ = false;
    QAction* copyDeviceIdentityAction_ = nullptr;
    QAction* devicesCopyValueAction_ = nullptr;
    QAction* modulesCopyValueAction_ = nullptr;
    QAction* updatesCopyValueAction_ = nullptr;
    QAction* snapshotsCopyValueAction_ = nullptr;
    QAction* createSnapshotAction_ = nullptr;
    QAction* restoreSnapshotAction_ = nullptr;
    QAction* deleteSnapshotAction_ = nullptr;
    QAction* diffSnapshotAction_ = nullptr;
    QAction* historySnapshotAction_ = nullptr;
    QLineEdit* snapshotFilterEdit_ = nullptr;
    // Diff pane, stacked with the detail tree: one is visible at a time, the
    // TUI's 'd' toggle in widget form.
    QTextEdit* snapshotDiffView_ = nullptr;
    QStackedWidget* snapshotsDetailStack_ = nullptr;
    // Durable recovery guidance for the last unconverged restore. Hidden when
    // there is nothing to recover from, so no empty box is left behind.
    QLabel* snapshotGuidanceLabel_ = nullptr;
    // Set while a restore preview is being fetched; the dialog opens only once
    // the diff lands, so the modal never changes content under the user.
    std::optional<std::string> pendingPreviewRestoreId_;
    // True while the diff pane (not a restore preview) is what was requested.
    bool snapshotDiffPaneRequested_ = false;
    std::string snapshotDiffForId_;
    // Future custody for Updates actions (refreshUpdates/installUpdate), called
    // directly on facade_ rather than through an injected Actions callback:
    // ApplicationFacade's documented lifetime contract requires every handle be
    // waited before the facade dies, so this window drains its own set in its
    // destructor rather than routing through the composition root's `pending`
    // (the pattern gui_app.cpp uses for Devices/Modules mutations).
    std::vector<std::future<void>> pending_;
};

}  // namespace devmgr::gui
