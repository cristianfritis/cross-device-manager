#include "gui/src/main_window.hpp"

#include "gui/src/prose_row_delegate.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include <QAction>
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QPalette>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTabWidget>
#include <QTextEdit>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "devmgr/app/detail_document.hpp"
#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/events.hpp"
#include "devmgr/core/models.hpp"

namespace devmgr::gui {
namespace {
// Tab indices, named where the toolbar tags each verb with its owner. The
// QTabWidget order is Devices | Modules | Updates | Snapshots.
constexpr int kDevicesTab = 0;
constexpr int kModulesTab = 1;
constexpr int kUpdatesTab = 2;
constexpr int kSnapshotsTab = 3;
// The tag a verb excluded by platform capability carries. No tab index ever
// equals it, so applyTabVisibility() cannot reveal such a verb on any tab — the
// exclusion is structural rather than a condition someone has to remember.
// Excluded verbs are also left out of the toolbar entirely, so this tag only
// matters for the few actions the window hands to a context menu.
constexpr int kNoTab = -1;
constexpr int kCopyValueRole = Qt::UserRole + 1;
constexpr int kMinListPaneWidth = 220;
constexpr int kMinDetailPaneWidth = 240;
constexpr int kTabularTargetChars = 56;
constexpr int kTabularChromeAllowance = 36;
constexpr int kCopyFeedbackMs = 3000;
constexpr int kDevicesLeftPercent = 38;
constexpr int kTabularLeftFloorPercent = 52;
constexpr int kPercentBase = 100;

// NOLINTBEGIN(cppcoreguidelines-owning-memory)
void appendDetailRow(QTreeWidgetItem* parent, const app::DetailRow& row, const QFont& fixedFont) {
    auto* item = new QTreeWidgetItem(parent);
    const bool unlabeled = row.label.empty();
    if (unlabeled) {
        item->setText(0, QString::fromStdString(row.value));
        item->setFirstColumnSpanned(true);
    } else {
        item->setText(0, QString::fromStdString(row.label));
        item->setText(1, QString::fromStdString(row.value));
    }
    const int valueCol = unlabeled ? 0 : 1;
    if (row.monospace) item->setFont(valueCol, fixedFont);
    if (row.kind == app::DetailRowKind::Warning) {
        QFont warnFont = item->font(valueCol);
        warnFont.setBold(true);
        item->setFont(valueCol, warnFont);
    }
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    if (row.copyValue.has_value() && !row.copyValue->empty()) {
        item->setData(0, kCopyValueRole, QString::fromStdString(*row.copyValue));
    }
}

void renderDetailDocument(QTreeWidget& tree, QWidget* headerWidget, QLabel* titleLabel,
                          QLabel* badgesLabel, const app::DetailDocument& doc) {
    tree.clear();
    if (headerWidget != nullptr && titleLabel != nullptr && badgesLabel != nullptr) {
        if (doc.headerTitle.has_value() && !doc.headerTitle->empty() &&
            !doc.emptyMessage.has_value()) {
            titleLabel->setText(QString::fromStdString(*doc.headerTitle));
            QString badgeLine;
            for (const auto& b : doc.headerBadges) {
                if (!badgeLine.isEmpty()) badgeLine += QStringLiteral("  ·  ");
                badgeLine += QStringLiteral("[%1]").arg(QString::fromStdString(b));
            }
            badgesLabel->setText(badgeLine);
            badgesLabel->setVisible(!badgeLine.isEmpty());
            headerWidget->setVisible(true);
        } else {
            headerWidget->setVisible(false);
        }
    }

    if (doc.emptyMessage.has_value()) {
        auto* item = new QTreeWidgetItem(&tree);
        item->setText(0, QString::fromStdString(*doc.emptyMessage));
        item->setFirstColumnSpanned(true);
        item->setFlags(Qt::ItemIsEnabled);
        tree.resizeColumnToContents(0);
        return;
    }

    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    QFont headerFont = tree.font();
    headerFont.setBold(true);

    for (const auto& section : doc.sections) {
        if (section.rows.empty()) continue;
        if (!section.title.empty()) {
            auto* header = new QTreeWidgetItem(&tree);
            header->setText(0, QString::fromStdString(section.title));
            header->setFlags(Qt::ItemIsEnabled);
            header->setFont(0, headerFont);
            for (const auto& row : section.rows) appendDetailRow(header, row, fixedFont);
            header->setExpanded(!section.collapsedByDefault);
        } else {
            for (const auto& row : section.rows) {
                auto* item = new QTreeWidgetItem(&tree);
                item->setText(0, QString::fromStdString(row.label));
                item->setText(1, QString::fromStdString(row.value));
                if (row.monospace) item->setFont(1, fixedFont);
                item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
                if (row.copyValue.has_value() && !row.copyValue->empty()) {
                    item->setData(0, kCopyValueRole, QString::fromStdString(*row.copyValue));
                }
            }
        }
    }
    tree.resizeColumnToContents(0);
    if (tree.columnWidth(0) < 175) tree.setColumnWidth(0, 175);
}
// NOLINTEND(cppcoreguidelines-owning-memory)

void configureSplitterPanes(QSplitter* splitter, QWidget* left, QWidget* right) {
    splitter->setChildrenCollapsible(false);
    left->setMinimumWidth(kMinListPaneWidth);
    right->setMinimumWidth(kMinDetailPaneWidth);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
}

// A desktop theme icon with a QStyle standard-icon fallback (DESIGN.md §4.4).
// If neither resolves, the action stays text-only: this product draws no one-off
// artwork, and the label is the real affordance either way.
void applyThemeIcon(QAction* action, const char* themeName, QStyle::StandardPixmap fallback,
                    const QWidget& owner) {
    QIcon icon = QIcon::fromTheme(QString::fromLatin1(themeName));
    if (icon.isNull()) icon = owner.style()->standardIcon(fallback);
    if (!icon.isNull()) action->setIcon(icon);
}

// Warning role (DESIGN.md §4.1) for the durable request banner: bold weight
// pairs with the color so the signal never rides on color alone (§10), and
// the color itself is picked from the palette's own light/dark reference
// values rather than a hard-coded theme (§7 — QPalette, not a QSS theme).
void styleAsWarning(QLabel& label) {
    QFont font = label.font();
    font.setBold(true);
    label.setFont(font);
    QPalette palette = label.palette();
    const bool dark = palette.color(QPalette::Window).lightness() < 128;
    // Amber-on-dark / ochre-on-light warning foregrounds (contrast pair, §10).
    static const QColor kWarnOnDark(0xE8, 0xB3, 0x5C);
    static const QColor kWarnOnLight(0x8A, 0x5B, 0x00);
    palette.setColor(QPalette::WindowText, dark ? kWarnOnDark : kWarnOnLight);
    label.setPalette(palette);
}
}  // namespace

// The constructor below is standard Qt widget-tree construction: raw `new`
// under Qt parent-child ownership (the window, layouts, and model parent
// delete the children), members assigned in the body interleaved with their
// setup, and the whole build in one function. gsl::owner and the
// member-initializer rule do not model Qt ownership, and splitting the build
// would only scatter a linear widget assembly. The cognitive-complexity
// suppression is the same judgment: the "complexity" is the branch count
// summed across the independent connect-lambdas (each trivial on its own),
// not one tangled control flow.
// NOLINTBEGIN(cppcoreguidelines-owning-memory)
// NOLINTBEGIN(cppcoreguidelines-prefer-member-initializer)
// NOLINTBEGIN(readability-function-size)
// NOLINTBEGIN(readability-function-cognitive-complexity)
MainWindow::MainWindow(app::ApplicationFacade& facade, app::DeviceListVM& listVm,
                       app::DeviceDetailVM& detailVm, app::StatusLineVM& statusVm,
                       app::ModulesVM& modulesVm, app::UpdatesVM& updatesVm,
                       app::SnapshotsVM& snapshotsVm, QtUiDispatcher& dispatcher,
                       runtime::EventBus& bus, Actions actions, QWidget* parent)
    : QMainWindow(parent),
      facade_(facade),
      listVm_(listVm),
      detailVm_(detailVm),
      statusVm_(statusVm),
      modulesVm_(modulesVm),
      updatesVm_(updatesVm),
      snapshotsVm_(snapshotsVm),
      deviceLogVm_(facade, dispatcher),
      bus_(bus),
      actions_(std::move(actions)) {
    setWindowTitle(QStringLiteral("Device Manager"));

    toolbar_ = addToolBar(QStringLiteral("main"));
    toolbar_->setMovable(false);
    // Text stays beside every icon (§4.4): destructive and advanced commands are
    // never reduced to a glyph, and an action's visible text is the accessible
    // name assistive technology reads (§10.1).
    toolbar_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    // Each verb is tagged with the tab that owns it, so updateActionPresentation()
    // can decide visibility by walking toolbar_->actions() rather than consulting
    // a second table that could drift from this construction site. The toolbar's
    // single linear order is grouped by owning tab and, within a tab, by §5.3
    // frequency and consequence — only one tab's run is ever visible, so one
    // order serves all four. Separators mark the group boundaries; a separator
    // whose neighbours are hidden is suppressed by updateToolbarSeparators().
    //
    // Platform capability is applied HERE and only here (gui-presentation:
    // "Platform membership SHALL be decided once from the platform capability
    // descriptor, and SHALL NOT be re-derived per frame or inferred from a
    // failed call"). It cannot change within a process, so updateActionPresentation()
    // never reads it: a verb the running platform cannot implement is not added
    // to the toolbar at all, which is stronger than hiding it — there is nothing
    // for a later pass to reveal, nothing for the separator pass to count, and
    // no disabled control asserting a state that does not exist.
    const pal::PlatformCapabilities caps = facade_.capabilities();
    const auto verb = [this](int tab, const QString& text) {
        QAction* action = toolbar_->addAction(text);
        action->setData(tab);
        return action;
    };
    // Same, gated: `supported` false means the running platform has no
    // implementation behind this verb. The action object is still created so
    // every accessor and every enablement call below stays valid and null-free,
    // but it is parented to the window instead of the toolbar and tagged kNoTab,
    // so it belongs to no tab's verb set.
    //
    // Which capability backs which verb is decided by what EXECUTES the verb,
    // not by which interface names it. Every mutation in this window — enable,
    // disable, bind, unbind, load, unload, and every snapshot verb — runs
    // through the privileged channel (ApplicationFacade::runChannelTask); the
    // app never calls IDeviceController or IDriverManager to mutate, and
    // IDriverManager supplies reads only. Gating those verbs on `deviceControl`
    // or `driverManagement` would therefore hide them on a coincidence rather
    // than on the capability whose absence actually makes them impossible. A
    // read-only platform reports all three unimplemented, so the observable
    // result is the same one the spec describes.
    const auto gatedVerb = [this, &verb](int tab, const QString& text, bool supported) {
        if (supported) return verb(tab, text);
        auto* action = new QAction(text, this);
        action->setData(kNoTab);
        action->setEnabled(false);
        // Explicitly invisible as well. A QAction that was never added to a
        // widget reports isVisible() == true by default, and applyTabVisibility()
        // walks only the toolbar's own actions — so without this an excluded
        // verb would answer "yes, I am visible" to any surface that asked, and
        // the first menu to adopt it would show it.
        action->setVisible(false);
        return action;
    };

    // ----- Devices: refresh, persistent enable/disable, bind, unbind ----------
    refreshAction_ = gatedVerb(kDevicesTab, QStringLiteral("Refresh"), caps.deviceEnumeration);
    applyThemeIcon(refreshAction_, "view-refresh", QStyle::SP_BrowserReload, *this);
    connect(refreshAction_, &QAction::triggered, this, [this] { actions_.onRefresh(); });

    toolbar_->addSeparator();
    toggleAction_ = gatedVerb(kDevicesTab, QStringLiteral("Disable"), caps.privilegedChannel);
    toggleAction_->setEnabled(false);
    connect(toggleAction_, &QAction::triggered, this, [this] {
        const auto id = listVm_.selectedDeviceId();
        const auto device = id ? facade_.findById(*id) : std::nullopt;
        if (!device) return;
        const bool enable = device->status == core::DeviceStatus::Disabled;
        const QString prompt = QStringLiteral("%1 %2?").arg(
            enable ? QStringLiteral("Enable") : QStringLiteral("Disable"),
            QString::fromStdString(core::displayDeviceName(*device)));
        if (askConfirm(prompt, enable ? QStringLiteral("Enable") : QStringLiteral("Disable")))
            actions_.onSetEnabled(*id, enable);
    });

    toolbar_->addSeparator();
    bindAction_ = gatedVerb(kDevicesTab, QStringLiteral("Bind driver…"), caps.privilegedChannel);
    connect(bindAction_, &QAction::triggered, this, [this] {
        const auto id = listVm_.selectedDeviceId();
        const auto device = id ? facade_.findById(*id) : std::nullopt;
        if (!device) return;
        QString prefill = QString::fromStdString(device->boundDriver.value_or(""));
        if (prefill.isEmpty()) {
            const auto candidates = facade_.driverInfo(*id);  // hardware-ID dropdown data
            if (!candidates.empty()) prefill = QString::fromStdString(candidates.front().name);
        }
        const QString driver =
            actions_.textInput
                ? actions_.textInput(QStringLiteral("Bind driver"), prefill)
                : QInputDialog::getText(this, QStringLiteral("Bind driver"),
                                        QStringLiteral("Driver name:"), QLineEdit::Normal, prefill);
        static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9_-]+$"));
        if (!driver.isEmpty() && valid.match(driver).hasMatch())
            actions_.onBindDriver(*id, driver.toStdString());
    });

    toolbar_->addSeparator();
    unbindAction_ =
        gatedVerb(kDevicesTab, QStringLiteral("Unbind driver (advanced)"), caps.privilegedChannel);
    connect(unbindAction_, &QAction::triggered, this, [this] {
        const auto id = listVm_.selectedDeviceId();
        const auto device = id ? facade_.findById(*id) : std::nullopt;
        if (!device) return;
        const auto verdict = facade_.canDisable(*id);
        if (!verdict.allowed) {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = "guard",
                .ok = false,
                .message =
                    "cannot unbind " + core::displayDeviceName(*device) + ": " + verdict.reason});
            return;
        }
        if (askConfirm(QStringLiteral("Unbind driver from %1? (not persistent)")
                           .arg(QString::fromStdString(core::displayDeviceName(*device))),
                       QStringLiteral("Unbind")))
            actions_.onUnbindDriver(*id);
    });

    // ----- Modules: additive load, then destructive unload --------------------
    loadModuleAction_ =
        gatedVerb(kModulesTab, QStringLiteral("Load Module…"), caps.privilegedChannel);
    connect(loadModuleAction_, &QAction::triggered, this, [this] {
        const QString name = actions_.textInput
                                 ? actions_.textInput(QStringLiteral("Load module"), QString{})
                                 : QInputDialog::getText(this, QStringLiteral("Load module"),
                                                         QStringLiteral("Module name:"));
        static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9_-]+$"));
        if (!name.isEmpty() && valid.match(name).hasMatch())
            actions_.onLoadModule(name.toStdString());
    });

    toolbar_->addSeparator();
    unloadModuleAction_ = gatedVerb(kModulesTab, QStringLiteral("Unload"), caps.privilegedChannel);
    connect(unloadModuleAction_, &QAction::triggered, this, [this] {
        const auto name = modulesVm_.selectedModule();
        if (!name) return;
        const auto verdict = facade_.canUnloadModule(*name);
        if (!verdict.allowed) {
            // StatusLineVM owns the status line (TTL + no wipe-by-wake) — see
            // the identical TUI pattern (tui/src/tui_app.cpp) (Phase 5 review F-1).
            bus_.publish(core::TaskCompletedEvent{
                .taskId = "guard",
                .ok = false,
                .message = "cannot unload " + *name + ": " + verdict.reason});
            return;
        }
        const QString prompt =
            QStringLiteral("Unload module %1?").arg(QString::fromStdString(*name));
        if (askConfirm(prompt, QStringLiteral("Unload"))) actions_.onUnloadModule(*name);
    });

    // ----- Updates: refresh, install, dismiss ---------------------------------
    refreshUpdatesAction_ =
        gatedVerb(kUpdatesTab, QStringLiteral("Refresh Updates"), caps.updateProviders);
    applyThemeIcon(refreshUpdatesAction_, "view-refresh", QStyle::SP_BrowserReload, *this);
    connect(refreshUpdatesAction_, &QAction::triggered, this,
            [this] { pruneAndPushPending(facade_.refreshUpdates()); });

    toolbar_->addSeparator();
    installUpdateAction_ =
        gatedVerb(kUpdatesTab, QStringLiteral("Install Update"), caps.updateProviders);
    applyThemeIcon(installUpdateAction_, "system-software-update", QStyle::SP_ArrowDown, *this);
    connect(installUpdateAction_, &QAction::triggered, this, [this] {
        const auto args = updatesVm_.selectedInstall();
        if (!args) {
            // StatusLineVM owns the status line (TTL + no wipe-by-wake) — the
            // same T1 F-1 pattern as the module/unbind guard refusals above,
            // and the identical wording the TUI publishes (tui/src/tui_app.cpp).
            bus_.publish(core::TaskCompletedEvent{
                .taskId = "guard",
                .ok = false,
                .message = updatesVm_.installInProgress()
                               ? "firmware installation already in progress — do not disconnect"
                               : "not installable from here (status-only or external "
                                 "download — run `fwupdmgr update`)"});
            return;
        }
        if (askConfirm(QString::fromStdString(args->confirmText), QStringLiteral("Install")))
            pruneAndPushPending(
                facade_.installUpdate(args->providerId, args->candidateId, args->release));
    });

    toolbar_->addSeparator();
    dismissRequestAction_ =
        gatedVerb(kUpdatesTab, QStringLiteral("Dismiss Request"), caps.updateProviders);
    applyThemeIcon(dismissRequestAction_, "window-close", QStyle::SP_DialogCloseButton, *this);
    connect(dismissRequestAction_, &QAction::triggered, this, [this] {
        updatesVm_.dismissRequest();
        updateRequestBannerLabel();
        updateActionPresentation();  // the dismissed request was this verb's object
    });

    // Snapshots verbs (Phase 7) — the TUI s/r/x keys as toolbar actions. Like
    // the Updates commands, they call the facade directly and keep custody in
    // pending_ (this window's own set, drained in the destructor). The ellipsis
    // on Create marks the label prompt (DESIGN.md §5.3).
    // ----- Snapshots: create, restore, inspect, delete -------------------------
    createSnapshotAction_ =
        gatedVerb(kSnapshotsTab, QStringLiteral("Create Snapshot…"), caps.privilegedChannel);
    connect(createSnapshotAction_, &QAction::triggered, this, [this] {
        // Label is optional (an unlabeled manual snapshot is valid, matching the
        // TUI). The real QInputDialog reports Cancel through `ok` so an empty
        // accept still creates; the injected seam always creates (tests drive
        // the label), the same contract loadModule uses.
        bool ok = true;
        const QString label = actions_.textInput
                                  ? actions_.textInput(QStringLiteral("Create snapshot"), QString{})
                                  : QInputDialog::getText(this, QStringLiteral("Create snapshot"),
                                                          QStringLiteral("Label (optional):"),
                                                          QLineEdit::Normal, QString{}, &ok);
        if (ok) pruneAndPushPending(facade_.createSnapshot(label.toStdString()));
    });

    // The ellipsis marks the preview step (DESIGN.md §5.3): restore now opens a
    // preview and only runs on explicit confirmation from it.
    toolbar_->addSeparator();
    restoreSnapshotAction_ =
        gatedVerb(kSnapshotsTab, QStringLiteral("Restore Snapshot…"), caps.privilegedChannel);
    connect(restoreSnapshotAction_, &QAction::triggered, this, [this] {
        const auto args = snapshotsVm_.selectedRestore();
        if (!args) {
            // Refused locally: placeholder row or corrupt/unsupported snapshot.
            // StatusLineVM owns the status line (TTL + no wipe-by-wake); the
            // wording is the shared VM-level string the TUI publishes verbatim
            // (tui/src/tui_app.cpp) — safety refusals stay visible (DESIGN.md
            // §5.3).
            bus_.publish(core::TaskCompletedEvent{
                .taskId = "guard",
                .ok = false,
                .message = "cannot restore: no healthy snapshot selected"});
            return;
        }
        // Async by construction: the preview's diff is an IPC round trip, so
        // the dialog is opened by the diff-ready hook rather than here. Opening
        // it now would either block the GUI thread or show a modal whose
        // content rewrites itself under the user.
        pendingPreviewRestoreId_ = args->id;
        snapshotsVm_.requestPreview(args->id);
        // In-progress affordance (DESIGN.md §6): block a duplicate submission
        // while the diff is in flight. Deliberately NOT a TaskCompletedEvent —
        // nothing has completed, and StatusLineVM's completion path is not a
        // progress channel.
        restoreSnapshotAction_->setEnabled(false);
    });

    // Diff and History inspect rows already on screen — the advanced group, kept
    // apart from the mutations above and the deletion below (§5.3, §10).
    toolbar_->addSeparator();
    diffSnapshotAction_ =
        gatedVerb(kSnapshotsTab, QStringLiteral("Diff Snapshot"), caps.privilegedChannel);
    connect(diffSnapshotAction_, &QAction::triggered, this, [this] {
        if (snapshotDiffPaneRequested_) {  // toggle back to the detail pane
            snapshotDiffPaneRequested_ = false;
            updateSnapshotsDetailPane();
            return;
        }
        const auto id = snapshotsVm_.selectedSnapshotId();
        if (!id) {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = "guard", .ok = false, .message = "cannot diff: no snapshot selected"});
            return;
        }
        // Remember which snapshot the pane describes: the selection can move
        // while it is open, and a silently re-labelled diff would be a lie.
        snapshotDiffForId_ = *id;
        snapshotDiffPaneRequested_ = true;
        snapshotsVm_.requestPreview(*id);
        updateSnapshotsDetailPane();
    });

    historySnapshotAction_ =
        gatedVerb(kSnapshotsTab, QStringLiteral("History"), caps.privilegedChannel);
    historySnapshotAction_->setCheckable(true);
    connect(historySnapshotAction_, &QAction::triggered, this,
            [this](bool on) { snapshotsVm_.setHistoryView(on); });

    toolbar_->addSeparator();
    deleteSnapshotAction_ =
        gatedVerb(kSnapshotsTab, QStringLiteral("Delete Snapshot"), caps.privilegedChannel);
    applyThemeIcon(deleteSnapshotAction_, "edit-delete", QStyle::SP_TrashIcon, *this);
    connect(deleteSnapshotAction_, &QAction::triggered, this, [this] {
        const auto args = snapshotsVm_.selectedDelete();
        if (!args) {
            bus_.publish(core::TaskCompletedEvent{
                .taskId = "guard",
                .ok = false,
                .message = "cannot delete: no deletable snapshot selected"});
            return;
        }
        if (askConfirm(QString::fromStdString(args->confirmText), QStringLiteral("Delete")))
            pruneAndPushPending(facade_.deleteSnapshot(args->id));
    });

    filterEdit_ = new QLineEdit;
    filterEdit_->setPlaceholderText(QStringLiteral("filter devices…"));
    filterEdit_->setClearButtonEnabled(true);
    connect(filterEdit_, &QLineEdit::textChanged, this,
            [this](const QString& text) { listVm_.setFilter(text.toStdString()); });

    auto* viewLabel = new QLabel(QStringLiteral("View:"));
    viewCombo_ = new QComboBox;
    viewCombo_->addItem(QStringLiteral("Bus"), static_cast<int>(core::DeviceView::Bus));
    viewCombo_->addItem(QStringLiteral("Type"), static_cast<int>(core::DeviceView::Type));
    viewCombo_->addItem(QStringLiteral("Connection"),
                        static_cast<int>(core::DeviceView::Connection));
    viewCombo_->addItem(QStringLiteral("Driver"), static_cast<int>(core::DeviceView::Driver));
    viewCombo_->setAccessibleName(QStringLiteral("Device view"));
    viewCombo_->setFocusPolicy(Qt::StrongFocus);
    viewLabel->setBuddy(viewCombo_);
    if (const int initialViewIdx = viewCombo_->findData(static_cast<int>(listVm_.view()));
        initialViewIdx >= 0) {
        viewCombo_->setCurrentIndex(initialViewIdx);
    }
    connect(viewCombo_, &QComboBox::currentIndexChanged, this, [this](int index) {
        const QVariant data = viewCombo_->itemData(index);
        if (!data.isValid()) return;
        listVm_.setView(static_cast<core::DeviceView>(data.toInt()));
    });

    devicesCountLabel_ = new QLabel;
    devicesCountLabel_->setAccessibleName(QStringLiteral("Device count"));
    {
        QPalette pal = devicesCountLabel_->palette();
        pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
        devicesCountLabel_->setPalette(pal);
    }

    auto* filterRow = new QWidget;
    auto* filterRowLayout = new QHBoxLayout(filterRow);
    filterRowLayout->setContentsMargins(0, 0, 0, 0);
    filterRowLayout->addWidget(filterEdit_, 1);
    filterRowLayout->addWidget(viewLabel, 0);
    filterRowLayout->addWidget(viewCombo_, 0);

    model_ = new DeviceListModel(listVm_, this);
    listView_ = new QTreeView;
    listView_->setModel(model_);
    listView_->setHeaderHidden(true);
    listView_->setRootIsDecorated(true);
    listView_->setItemsExpandable(true);
    listView_->setUniformRowHeights(true);
    listView_->setAnimated(false);
    listView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    listView_->expandAll();

    // Same action doubles as the list's context menu — but only when the
    // platform implements it. A verb excluded from the toolbar must not
    // reappear here: the context menu is a surface too, and an excluded verb is
    // not advertised anywhere.
    if (toggleAction_->data().toInt() != kNoTab) listView_->addAction(toggleAction_);
    copyDeviceIdentityAction_ = new QAction(QStringLiteral("Copy device identity"), this);
    copyDeviceIdentityAction_->setEnabled(false);
    connect(copyDeviceIdentityAction_, &QAction::triggered, this,
            [this] { copySelectedDeviceIdentity(); });
    listView_->addAction(copyDeviceIdentityAction_);
    listView_->setContextMenuPolicy(Qt::ActionsContextMenu);

    devicesDetail_ = makeDetailPanel(devicesCopyValueAction_, /*includeDeviceIdCopy=*/true);
    detailTree_ = devicesDetail_.tree;

    // On-demand device kernel log pane (S06 / diag-kmsg): strictly hidden on
    // platforms without kernelLog capability, and never loaded at startup.
    deviceLogButton_ = new QToolButton;
    deviceLogButton_->setText(QStringLiteral("Kernel Log"));
    deviceLogButton_->setCheckable(true);
    deviceLogButton_->setAutoRaise(true);
    deviceLogButton_->setEnabled(false);
    deviceLogButton_->setAccessibleName(QStringLiteral("Toggle device kernel log"));

    refreshDeviceLogButton_ = new QToolButton;
    refreshDeviceLogButton_->setText(QStringLiteral("Refresh Log"));
    refreshDeviceLogButton_->setAutoRaise(true);
    refreshDeviceLogButton_->setVisible(false);
    refreshDeviceLogButton_->setAccessibleName(QStringLiteral("Refresh device kernel log"));

    deviceLogHeaderLabel_ = new QLabel;
    deviceLogHeaderLabel_->setWordWrap(false);
    {
        QPalette pal = deviceLogHeaderLabel_->palette();
        pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
        deviceLogHeaderLabel_->setPalette(pal);
    }

    deviceLogBar_ = new QWidget;
    auto* deviceLogBarLayout = new QHBoxLayout(deviceLogBar_);
    deviceLogBarLayout->setContentsMargins(4, 2, 4, 2);
    deviceLogBarLayout->setSpacing(6);
    deviceLogBarLayout->addWidget(deviceLogButton_, 0);
    deviceLogBarLayout->addWidget(refreshDeviceLogButton_, 0);
    deviceLogBarLayout->addWidget(deviceLogHeaderLabel_, 1);
    deviceLogBar_->setVisible(caps.kernelLog);

    deviceLogView_ = new QTextEdit;
    deviceLogView_->setReadOnly(true);
    deviceLogView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    deviceLogView_->setAccessibleName(QStringLiteral("Device kernel log"));

    devicesDetailStack_ = new QStackedWidget;
    devicesDetailStack_->addWidget(devicesDetail_.container);
    devicesDetailStack_->addWidget(deviceLogView_);

    auto* devicesRight = new QWidget;
    auto* devicesRightLayout = new QVBoxLayout(devicesRight);
    devicesRightLayout->setContentsMargins(0, 0, 0, 0);
    devicesRightLayout->setSpacing(2);
    devicesRightLayout->addWidget(deviceLogBar_, 0);
    devicesRightLayout->addWidget(devicesDetailStack_, 1);

    connect(deviceLogButton_, &QToolButton::toggled, this, [this](bool checked) {
        deviceLogOpen_ = checked;
        if (checked) {
            if (const auto id = listVm_.selectedDeviceId()) {
                deviceLogForId_ = *id;
                deviceLogVm_.loadOrRefresh(*id);
            }
        }
        updateDeviceLogPane();
    });
    connect(refreshDeviceLogButton_, &QToolButton::clicked, this, [this] {
        if (const auto id = listVm_.selectedDeviceId()) {
            deviceLogForId_ = *id;
            deviceLogVm_.loadOrRefresh(*id);
            updateDeviceLogPane();
        }
    });
    deviceLogVm_.setOnChanged([this] { updateDeviceLogPane(); });

    // devmgrd owns every mutation verb on this page and the disabled-state
    // overlay behind its rows, so an unreachable daemon is explained here too
    // (§14 F1). Full-width above the splitter; collapses when healthy.
    const AvailabilityBanner devicesBanner = makeAvailabilityBanner();
    devicesBannerRow_ = devicesBanner.row;
    devicesBannerLabel_ = devicesBanner.label;
    devicesDetailsButton_ = devicesBanner.details;
    devicesDiagnosticLabel_ = devicesBanner.diagnostic;
    devicesBannerRow_->setVisible(false);
    devicesBannerLabel_->setVisible(false);
    connect(devicesDetailsButton_, &QToolButton::toggled, this,
            [this](bool) { updateDevicesDisclosure(); });

    auto* left = new QWidget;
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addWidget(filterRow);
    leftLayout->addWidget(devicesCountLabel_);
    leftLayout->addWidget(listView_);

    devicesSplitter_ = new QSplitter;
    configureSplitterPanes(devicesSplitter_, left, devicesRight);

    auto* devicesPage = new QWidget;
    auto* devicesPageLayout = new QVBoxLayout(devicesPage);
    devicesPageLayout->setContentsMargins(0, 0, 0, 0);
    devicesPageLayout->addWidget(devicesBannerRow_);
    devicesPageLayout->addWidget(devicesDiagnosticLabel_);
    devicesPageLayout->addWidget(devicesSplitter_, 1);

    // Modules page: full-width banner above splitter; filter + real 5-column table left, detail
    // right.
    const AvailabilityBanner modulesBanner = makeAvailabilityBanner();
    modulesBannerRow_ = modulesBanner.row;
    bannerLabel_ = modulesBanner.label;
    modulesDetailsButton_ = modulesBanner.details;
    modulesDiagnosticLabel_ = modulesBanner.diagnostic;
    connect(modulesDetailsButton_, &QToolButton::toggled, this,
            [this](bool) { updateModulesDisclosure(); });
    moduleFilterEdit_ = new QLineEdit;
    moduleFilterEdit_->setPlaceholderText(QStringLiteral("filter modules…"));
    moduleFilterEdit_->setClearButtonEnabled(true);
    connect(moduleFilterEdit_, &QLineEdit::textChanged, this,
            [this](const QString& text) { modulesVm_.setFilter(text.toStdString()); });
    modulesCountLabel_ = new QLabel;
    modulesCountLabel_->setAccessibleName(QStringLiteral("Module count"));
    {
        QPalette pal = modulesCountLabel_->palette();
        pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
        modulesCountLabel_->setPalette(pal);
    }

    auto* modulesFilterRow = new QWidget;
    auto* modulesFilterLayout = new QHBoxLayout(modulesFilterRow);
    modulesFilterLayout->setContentsMargins(0, 0, 0, 0);
    modulesFilterLayout->addWidget(moduleFilterEdit_, 1);
    modulesFilterLayout->addWidget(modulesCountLabel_, 0);

    moduleModel_ = new ModuleListModel(modulesVm_, this);
    modulesView_ = new QTreeView;
    modulesView_->setModel(moduleModel_);
    modulesView_->setRootIsDecorated(false);
    modulesView_->setItemsExpandable(false);
    modulesView_->setUniformRowHeights(true);
    modulesView_->setAlternatingRowColors(true);
    modulesView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    modulesView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    modulesView_->header()->setStretchLastSection(true);
    modulesView_->setColumnWidth(ModuleListModel::kColName, 195);
    modulesView_->setColumnWidth(ModuleListModel::kColSigned, 110);
    modulesView_->setColumnWidth(ModuleListModel::kColRef, 44);
    modulesView_->setColumnWidth(ModuleListModel::kColSize, 72);

    modulesDetail_ = makeDetailPanel(modulesCopyValueAction_, /*includeDeviceIdCopy=*/false);
    moduleDetailTree_ = modulesDetail_.tree;

    auto* modulesLeft = new QWidget;
    auto* modulesLeftLayout = new QVBoxLayout(modulesLeft);
    modulesLeftLayout->setContentsMargins(0, 0, 0, 0);
    modulesLeftLayout->addWidget(modulesFilterRow);
    modulesLeftLayout->addWidget(modulesView_);
    modulesSplitter_ = new QSplitter;
    configureSplitterPanes(modulesSplitter_, modulesLeft, modulesDetail_.container);

    auto* modulesPage = new QWidget;
    auto* modulesPageLayout = new QVBoxLayout(modulesPage);
    modulesPageLayout->setContentsMargins(0, 0, 0, 0);
    modulesPageLayout->addWidget(modulesBannerRow_);
    modulesPageLayout->addWidget(modulesDiagnosticLabel_);
    modulesPageLayout->addWidget(modulesSplitter_, 1);

    // Updates page: consolidated full-width banner + durable request banner above splitter.
    const AvailabilityBanner updatesBanner = makeAvailabilityBanner();
    updatesBannerRow_ = updatesBanner.row;
    updatesBannerLabel_ = updatesBanner.label;
    updatesDetailsButton_ = updatesBanner.details;
    updatesDiagnosticLabel_ = updatesBanner.diagnostic;
    connect(updatesDetailsButton_, &QToolButton::toggled, this,
            [this](bool) { updateAvailabilityDisclosure(); });
    requestBannerLabel_ = new QLabel;
    requestBannerLabel_->setWordWrap(true);
    requestBannerLabel_->setVisible(false);  // shown only while requestBanner() is non-empty
    styleAsWarning(*requestBannerLabel_);
    updateModel_ = new UpdateListModel(updatesVm_, this);
    updatesView_ = new QTreeView;
    updatesView_->setModel(updateModel_);
    updatesView_->setRootIsDecorated(true);
    updatesView_->setItemsExpandable(true);
    updatesView_->setUniformRowHeights(true);
    updatesView_->setAlternatingRowColors(true);
    updatesView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    updatesView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    updatesView_->header()->setStretchLastSection(true);
    updatesView_->setColumnWidth(UpdateListModel::kColComponent, 220);
    updatesView_->setColumnWidth(UpdateListModel::kColProvider, 64);
    updatesView_->setColumnWidth(UpdateListModel::kColVersion, 145);
    updatesView_->expandAll();

    // Same action doubles as the list's context menu.
    updatesView_->addAction(installUpdateAction_);
    updatesView_->setContextMenuPolicy(Qt::ActionsContextMenu);

    updatesDetail_ = makeDetailPanel(updatesCopyValueAction_, /*includeDeviceIdCopy=*/false);
    updatesDetailTree_ = updatesDetail_.tree;

    updatesSplitter_ = new QSplitter;
    configureSplitterPanes(updatesSplitter_, updatesView_, updatesDetail_.container);

    auto* updatesPage = new QWidget;
    auto* updatesPageLayout = new QVBoxLayout(updatesPage);
    updatesPageLayout->setContentsMargins(0, 0, 0, 0);
    updatesPageLayout->addWidget(updatesBannerRow_);
    updatesPageLayout->addWidget(updatesDiagnosticLabel_);
    updatesPageLayout->addWidget(requestBannerLabel_);
    updatesPageLayout->addWidget(updatesSplitter_, 1);

    // Snapshots page: consolidated full-width banner above splitter; filter + list left.
    const AvailabilityBanner snapshotsBanner = makeAvailabilityBanner();
    snapshotsBannerRow_ = snapshotsBanner.row;
    snapshotsBannerLabel_ = snapshotsBanner.label;
    snapshotsDetailsButton_ = snapshotsBanner.details;
    snapshotsDiagnosticLabel_ = snapshotsBanner.diagnostic;
    snapshotsBannerRow_->setVisible(false);
    snapshotsBannerLabel_->setVisible(false);  // no counts until tab is entered (B4)
    connect(snapshotsDetailsButton_, &QToolButton::toggled, this,
            [this](bool) { updateSnapshotsDisclosure(); });
    snapshotModel_ = new SnapshotListModel(snapshotsVm_, this);
    snapshotsView_ = new QListView;
    snapshotsView_->setModel(snapshotModel_);
    snapshotsView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    snapshotsView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    snapshotFilterEdit_ = new QLineEdit;
    snapshotFilterEdit_->setPlaceholderText(QStringLiteral("filter snapshots…"));
    snapshotFilterEdit_->setAccessibleName(QStringLiteral("Filter snapshots"));
    connect(snapshotFilterEdit_, &QLineEdit::textChanged, this,
            [this](const QString& text) { snapshotsVm_.setFilter(text.toStdString()); });

    // Restore/Delete/Diff double as the list's context menu (the Updates page idiom).
    snapshotsView_->addAction(restoreSnapshotAction_);
    snapshotsView_->addAction(deleteSnapshotAction_);
    snapshotsView_->addAction(diffSnapshotAction_);
    snapshotsView_->setContextMenuPolicy(Qt::ActionsContextMenu);

    snapshotsDetail_ = makeDetailPanel(snapshotsCopyValueAction_, /*includeDeviceIdCopy=*/false);
    snapshotsDetailTree_ = snapshotsDetail_.tree;

    // Read-only diff view, fixed font so the shared fixed-column diff rows line
    // up exactly as they do in the terminal.
    snapshotDiffView_ = new QTextEdit;
    snapshotDiffView_->setReadOnly(true);
    snapshotDiffView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    snapshotDiffView_->setAccessibleName(QStringLiteral("Snapshot differences"));

    snapshotsDetailStack_ = new QStackedWidget;
    snapshotsDetailStack_->addWidget(snapshotsDetail_.container);
    snapshotsDetailStack_->addWidget(snapshotDiffView_);

    snapshotScopeLabel_ = new QLabel(QString::fromStdString(app::SnapshotsVM::scopeNote()));
    snapshotScopeLabel_->setWordWrap(true);
    snapshotScopeLabel_->setAccessibleName(QStringLiteral("Snapshot backup scope"));
    {
        QPalette pal = snapshotScopeLabel_->palette();
        pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
        snapshotScopeLabel_->setPalette(pal);
    }

    auto* snapshotsLeft = new QWidget;
    auto* snapshotsLeftLayout = new QVBoxLayout(snapshotsLeft);
    snapshotsLeftLayout->setContentsMargins(0, 0, 0, 0);
    snapshotsLeftLayout->addWidget(snapshotFilterEdit_);
    snapshotsLeftLayout->addWidget(snapshotScopeLabel_);
    snapshotsLeftLayout->addWidget(snapshotsView_);

    // Guidance sits under both panes: it belongs to the last restore, not to
    // the current selection. Hidden until there is something to recover from.
    snapshotGuidanceLabel_ = new QLabel;
    snapshotGuidanceLabel_->setWordWrap(true);
    snapshotGuidanceLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    snapshotGuidanceLabel_->setAccessibleName(QStringLiteral("Restore recovery guidance"));
    snapshotGuidanceLabel_->hide();

    snapshotsSplitter_ = new QSplitter;
    configureSplitterPanes(snapshotsSplitter_, snapshotsLeft, snapshotsDetailStack_);

    auto* snapshotsPage = new QWidget;
    auto* snapshotsPageLayout = new QVBoxLayout(snapshotsPage);
    snapshotsPageLayout->setContentsMargins(0, 0, 0, 0);
    snapshotsPageLayout->addWidget(snapshotsBannerRow_);
    snapshotsPageLayout->addWidget(snapshotsDiagnosticLabel_);
    snapshotsPageLayout->addWidget(snapshotsSplitter_, 1);
    snapshotsPageLayout->addWidget(snapshotGuidanceLabel_);

    tabs_ = new QTabWidget;
    tabs_->addTab(devicesPage, QStringLiteral("Devices"));
    tabs_->addTab(modulesPage, QStringLiteral("Modules"));
    tabs_->addTab(updatesPage, tr("Updates"));
    tabs_->addTab(snapshotsPage, tr("Snapshots"));
    setCentralWidget(tabs_);

    // Accessibility pass (beta-06 task 3.5, DESIGN.md §10 + design decision 11).
    // Everything below is presentation-only: names for assistive tech, keyboard
    // shortcuts, a coherent tab order, a minimum window size, and explicit row
    // elision. No behavior or wording changes — the VMs stay the source of truth.

    // Minimum window size: DESIGN.md §3.1 requires the GUI to remain usable at
    // 800x520 (labels may wrap, secondary metadata may elide, but selection,
    // primary actions, and status stay reachable). Qt refuses to shrink below.
    constexpr int kMinWindowWidth = 800;
    constexpr int kMinWindowHeight = 520;
    setMinimumSize(kMinWindowWidth, kMinWindowHeight);

    // Accessible names for the focusable, otherwise-unlabelled controls so
    // assistive technology announces a meaningful name (DESIGN.md §10; the
    // toolbar QActions already carry their visible text as their name). The
    // snapshot filter/diff/guidance names were set at task 3.3 and are kept.
    tabs_->setAccessibleName(QStringLiteral("Views"));
    filterEdit_->setAccessibleName(QStringLiteral("Filter devices"));
    listView_->setAccessibleName(QStringLiteral("Devices"));
    detailTree_->setAccessibleName(QStringLiteral("Device details"));
    moduleFilterEdit_->setAccessibleName(QStringLiteral("Filter modules"));
    modulesView_->setAccessibleName(QStringLiteral("Modules"));
    moduleDetailTree_->setAccessibleName(QStringLiteral("Module details"));
    updatesView_->setAccessibleName(QStringLiteral("Updates"));
    updatesDetailTree_->setAccessibleName(QStringLiteral("Update details"));
    snapshotsView_->setAccessibleName(QStringLiteral("Snapshots"));
    snapshotsDetailTree_->setAccessibleName(QStringLiteral("Snapshot details"));

    // Rows elide long values so a wide name/reason/path never pushes the layout
    // (DESIGN.md §2.4); the full value stays reachable in the detail pane.
    for (QAbstractItemView* view :
         {static_cast<QAbstractItemView*>(listView_), static_cast<QAbstractItemView*>(modulesView_),
          static_cast<QAbstractItemView*>(updatesView_),
          static_cast<QAbstractItemView*>(snapshotsView_)}) {
        view->setTextElideMode(Qt::ElideRight);
    }
    snapshotsView_->setWordWrap(false);
    listView_->setWordWrap(false);
    modulesView_->setWordWrap(false);
    updatesView_->setWordWrap(false);

    // ProseRowDelegate wraps wholly-unsupported prose rows while keeping data rows elided.
    for (QAbstractItemView* view : {static_cast<QAbstractItemView*>(modulesView_),
                                    static_cast<QAbstractItemView*>(updatesView_),
                                    static_cast<QAbstractItemView*>(snapshotsView_)})
        view->setItemDelegate(new ProseRowDelegate(view));

    // Keyboard shortcuts (DESIGN.md §10 keyboard-complete operation): tab
    // switching plus the per-view primary verb. The verb actions are gated to
    // their tab in updateActionPresentation(), so a shortcut fired off-tab is
    // inert rather than acting on the wrong view.
    //
    // A verb excluded by platform capability gets NO binding at all
    // (gui-presentation: "SHALL NOT be bound at all, so that pressing it does
    // nothing and it is not advertised anywhere") — an unbound key cannot fire,
    // and Qt cannot advertise a sequence on an action that carries none.
    const auto bindShortcut = [](QAction* action, const QKeySequence& keys) {
        if (action->data().toInt() == kNoTab) return;
        action->setShortcut(keys);
    };
    bindShortcut(refreshAction_, QKeySequence::Refresh);              // F5
    bindShortcut(toggleAction_, QKeySequence(Qt::CTRL | Qt::Key_E));  // enable/disable
    bindShortcut(loadModuleAction_, QKeySequence(Qt::CTRL | Qt::Key_L));
    bindShortcut(createSnapshotAction_, QKeySequence(Qt::CTRL | Qt::Key_N));
    for (int i = 0; i < tabs_->count(); ++i) {
        // Ctrl+1..Ctrl+4 jump straight to a tab. Parented to the window so Qt
        // owns them; the functor drives the same currentChanged path as a click.
        auto* jump =
            new QShortcut(QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i)), this);
        connect(jump, &QShortcut::activated, this, [this, i] { tabs_->setCurrentIndex(i); });
    }

    // Explicit tab order per page follows visual reading order: full-width
    // availability disclosure (when visible) -> filter -> view selector ->
    // collection list -> detail pane (DESIGN.md §10.1).
    setTabOrder(devicesDetailsButton_, filterEdit_);
    setTabOrder(filterEdit_, viewCombo_);
    setTabOrder(viewCombo_, listView_);
    setTabOrder(listView_, detailTree_);
    setTabOrder(modulesDetailsButton_, moduleFilterEdit_);
    setTabOrder(moduleFilterEdit_, modulesView_);
    setTabOrder(modulesView_, moduleDetailTree_);
    setTabOrder(updatesDetailsButton_, updatesView_);
    setTabOrder(updatesView_, updatesDetailTree_);
    setTabOrder(snapshotsDetailsButton_, snapshotFilterEdit_);
    setTabOrder(snapshotFilterEdit_, snapshotsView_);
    setTabOrder(snapshotsView_, snapshotsDetailStack_);

    // Tab entry mirrors the TUI's 'm'/'u' cycle: banner(s) recomputed (they
    // read sysfs/the PAL — never per frame), fresh snapshot, async work
    // (signature fill / update refresh) fired so entering the tab never shows
    // stale data.
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        updateActionPresentation();
        // Tab-aware composition (review I-1): entering Updates must fold
        // installProgressText() in; leaving it must fall back to the shared
        // status line — same as the taskExecuted wake path below.
        updateStatusBar();
        if (index == 0) {
            updateDevicesBannerLabel();
        } else if (index == 1) {
            updateModulesBannerLabel();
            modulesVm_.rebuild();
            modulesVm_.fillSignatures();
        } else if (index == 2) {
            updateUpdatesBannerLabel();
            updateRequestBannerLabel();
            updatesVm_.rebuild();
            pruneAndPushPending(facade_.refreshUpdates());
        } else if (index == 3) {
            updateSnapshotsBannerLabel();
            snapshotsVm_.rebuild();
            pruneAndPushPending(facade_.refreshSnapshots());
        }
    });

    // View selection mirrors the VM via hierarchical <-> flat row mapping.
    connect(listView_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (current.isValid()) {
                    const int flatRow = model_->flatVmRowForIndex(current);
                    if (flatRow >= 0) listVm_.selectedRef() = flatRow;
                }
                updateDetailPane();
                updateActionPresentation();
            });
    // After a rebuild the VM has re-resolved the selection by DeviceId; expand
    // the collapsible tree, update the match counter, and re-apply selection.
    connect(model_, &QAbstractItemModel::modelReset, this, [this] {
        if (const int idx = viewCombo_->findData(static_cast<int>(listVm_.view()));
            idx >= 0 && viewCombo_->currentIndex() != idx) {
            const QSignalBlocker blocker(viewCombo_);
            viewCombo_->setCurrentIndex(idx);
        }
        listView_->expandAll();
        updateDevicesCountLabel();
        syncSelectionFromVm();
        updateDetailPane();
        updateActionPresentation();
        if (tabs_->currentIndex() == 0) updateDevicesBannerLabel();
    });

    connect(modulesView_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (current.isValid()) modulesVm_.selectedRef() = current.row();
                updateModuleDetailPane();
                updateActionPresentation();
            });
    auto syncProsePresentation = [](QTreeView* view) {
        auto* m = view->model();
        const bool proseOnly =
            m != nullptr && m->rowCount() == 1 && m->index(0, 0).data(kProseRowRole).toBool();
        view->setHeaderHidden(proseOnly);
        view->setUniformRowHeights(!proseOnly);
        if (m != nullptr) {
            for (int c = 1; c < m->columnCount(); ++c) view->setColumnHidden(c, proseOnly);
            view->header()->setSectionResizeMode(
                0, proseOnly ? QHeaderView::Stretch : QHeaderView::Interactive);
        }
        view->setHorizontalScrollBarPolicy(proseOnly ? Qt::ScrollBarAlwaysOff
                                                     : Qt::ScrollBarAsNeeded);
    };
    syncProsePresentation(modulesView_);
    syncProsePresentation(updatesView_);

    connect(moduleModel_, &QAbstractItemModel::modelReset, this, [this, syncProsePresentation] {
        syncProsePresentation(modulesView_);
        updateModulesCountLabel();
        updateModuleDetailPane();
        if (tabs_->currentIndex() == 1) {
            updateActionPresentation();
            updateModulesBannerLabel();
        }
    });

    connect(updatesView_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (current.isValid()) {
                    const int flatRow = updateModel_->flatVmRowForIndex(current);
                    if (flatRow >= 0) updatesVm_.selectedRef() = flatRow;
                }
                updateUpdatesDetailPane();
                updateActionPresentation();
            });
    connect(updateModel_, &QAbstractItemModel::modelReset, this, [this, syncProsePresentation] {
        syncProsePresentation(updatesView_);
        updatesView_->expandAll();
        for (int r = 0; r < updateModel_->rowCount(); ++r) {
            updatesView_->setFirstColumnSpanned(r, {}, true);
        }
        syncUpdatesSelectionFromVm();
        updateUpdatesDetailPane();
        if (tabs_->currentIndex() == 2) updateActionPresentation();
    });

    connect(snapshotsView_->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (current.isValid()) snapshotsVm_.selectedRef() = current.row();
                updateSnapshotsDetailPane();
                updateActionPresentation();
            });
    // A requested diff landed. Two consumers: the diff pane repaints, and a
    // pending restore preview finally has content to show — which is when its
    // dialog opens, never before (a modal whose text rewrites itself under the
    // user is worse than a brief wait).
    snapshotsVm_.setDiffReadyHook([this] {
        updateSnapshotsDetailPane();
        if (!pendingPreviewRestoreId_) return;
        const std::string id = *pendingPreviewRestoreId_;
        pendingPreviewRestoreId_.reset();
        updateActionPresentation();  // release the duplicate-submission block
        QString prompt;
        for (const std::string& line : snapshotsVm_.previewLines())
            prompt += QString::fromStdString(line) + QLatin1Char('\n');
        if (askConfirm(prompt.trimmed(), QStringLiteral("Restore")))
            pruneAndPushPending(facade_.restoreSnapshot(id));
    });

    connect(snapshotModel_, &QAbstractItemModel::modelReset, this, [this] {
        updateSnapshotsDetailPane();
        // A snapshot-side reset also lands on the cross-frontend refresh path
        // (a CLI/other-UI mutation → SnapshotsRefreshedEvent → rebuild): keep the
        // counts banner in step with the list, and re-gate the verbs — but only
        // while the Snapshots tab is current (F-1 gating, extended here).
        if (tabs_->currentIndex() == 3) {
            updateSnapshotsBannerLabel();
            updateActionPresentation();
        }
    });

    // The Qt analogue of the TUI re-rendering on Event::Custom: StatusLineVM
    // posts a wake closure on every message set/clear; re-read text() then.
    // Review lesson (T11): a banner/request-banner/action-enablement computed
    // only on tab entry goes stale after an async refresh or install completes
    // while the tab stays current — refresh those here too, gated to the
    // Updates tab like the reset guard above.
    connect(&dispatcher, &QtUiDispatcher::taskExecuted, this, [this] {
        updateStatusBar();
        if (tabs_->currentIndex() == 0) {
            updateDevicesBannerLabel();
        } else if (tabs_->currentIndex() == 1) {
            updateModulesBannerLabel();
        } else if (tabs_->currentIndex() == 2) {
            updateUpdatesBannerLabel();
            updateRequestBannerLabel();
            updateActionPresentation();
        } else if (tabs_->currentIndex() == 3) {
            // A create/restore/delete completion wakes here (TaskCompletedEvent →
            // StatusLineVM); the banner reads the rebuilt metas, so refresh it
            // and re-gate the verbs while the Snapshots tab stays current.
            updateSnapshotsBannerLabel();
            updateActionPresentation();
        }
    });

    updateDevicesCountLabel();
    updateModulesCountLabel();
    for (int r = 0; r < updateModel_->rowCount(); ++r) {
        updatesView_->setFirstColumnSpanned(r, {}, true);
    }
    updateDetailPane();  // "(no device selected)" until something is chosen
    updateModuleDetailPane();
    updateUpdatesDetailPane();
    updateSnapshotsDetailPane();
    updateActionPresentation();
    updateDevicesBannerLabel();
}
// NOLINTEND(readability-function-cognitive-complexity)
// NOLINTEND(readability-function-size)
// NOLINTEND(cppcoreguidelines-prefer-member-initializer)
// NOLINTEND(cppcoreguidelines-owning-memory)

MainWindow::~MainWindow() {
    // This window's own future custody (Updates actions call facade_ directly
    // rather than through an injected Actions callback — see the pending_
    // member comment in main_window.hpp): wait every outstanding handle before
    // the composition root tears the facade down, exactly like gui_app.cpp's
    // drainPending() and tui_app.cpp's identical contract.
    for (auto& f : pending_) {
        if (f.valid()) f.wait();
    }
}

bool MainWindow::askConfirm(const QString& prompt, const QString& acceptVerb) {
    if (actions_.confirm) return actions_.confirm(prompt);
    if (acceptVerb.isEmpty()) {
        return QMessageBox::question(this, QStringLiteral("Confirm"), prompt) == QMessageBox::Yes;
    }
    // DESIGN.md §5.4 / §5.6: primary button repeats the verb; safer Cancel keeps
    // initial focus.
    QMessageBox box(QMessageBox::Question, acceptVerb, prompt, QMessageBox::NoButton, this);
    QPushButton* acceptBtn = box.addButton(acceptVerb, QMessageBox::AcceptRole);
    QPushButton* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.setEscapeButton(cancelBtn);
    box.exec();
    return box.clickedButton() == acceptBtn;
}

void MainWindow::syncSelectionFromVm() {
    const int row = listVm_.selectedRef();
    const QModelIndex idx =
        (row >= 0 && !listVm_.isHeader(row)) ? model_->indexForFlatVmRow(row) : QModelIndex{};
    if (idx.isValid()) {
        listView_->setCurrentIndex(idx);
        listView_->scrollTo(idx);
    } else {
        listView_->clearSelection();
        listView_->setCurrentIndex(QModelIndex{});
    }
}

void MainWindow::syncUpdatesSelectionFromVm() {
    const int row = updatesVm_.selectedRef();
    const QModelIndex idx = (row >= 0 && !updatesVm_.isHeader(row))
                                ? updateModel_->indexForFlatVmRow(row)
                                : QModelIndex{};
    if (idx.isValid()) {
        updatesView_->setCurrentIndex(idx);
    }
}

void MainWindow::updateDevicesCountLabel() {
    const std::string summary = listVm_.countSummary();
    devicesCountLabel_->setText(QString::fromStdString(summary));
    devicesCountLabel_->setVisible(!summary.empty());
}

void MainWindow::updateModulesCountLabel() {
    const std::string summary = modulesVm_.countSummary();
    modulesCountLabel_->setText(QString::fromStdString(summary));
    modulesCountLabel_->setVisible(!summary.empty());
}

void MainWindow::updateDetailPane() {
    renderDetailDocument(*detailTree_, devicesDetail_.header, devicesDetail_.title,
                         devicesDetail_.badges,
                         detailVm_.detailDocument(listVm_.selectedDeviceId()));
    updateDetailCopyAction(detailTree_, devicesCopyValueAction_);
    updateDeviceLogPane();
}

void MainWindow::updateDeviceLogPane() {
    const bool supported = facade_.capabilities().kernelLog;
    const auto selectedId = listVm_.selectedDeviceId();
    deviceLogBar_->setVisible(supported);
    deviceLogButton_->setEnabled(supported && selectedId.has_value());
    if (!supported) {
        deviceLogOpen_ = false;
        devicesDetailStack_->setCurrentWidget(devicesDetail_.container);
        return;
    }
    const bool showLog = deviceLogOpen_ && deviceLogForId_.has_value();
    refreshDeviceLogButton_->setVisible(showLog);
    refreshDeviceLogButton_->setEnabled(selectedId.has_value() && !deviceLogVm_.loading());
    devicesDetailStack_->setCurrentWidget(showLog
                                              ? static_cast<QWidget*>(deviceLogView_)
                                              : static_cast<QWidget*>(devicesDetail_.container));
    if (!showLog) {
        deviceLogHeaderLabel_->clear();
        return;
    }
    const auto shownDevice = facade_.findById(*deviceLogForId_);
    QString header =
        QStringLiteral("Kernel log — %1")
            .arg(shownDevice ? QString::fromStdString(core::displayDeviceName(*shownDevice))
                             : QString::fromStdString(deviceLogForId_->value));
    if (selectedId && *selectedId != *deviceLogForId_) {
        header += QStringLiteral(" (click Refresh Log to load selected device)");
    }
    deviceLogHeaderLabel_->setText(header);
    QString text;
    for (const std::string& line : deviceLogVm_.displayLines()) {
        text += QString::fromStdString(line) + QLatin1Char('\n');
    }
    deviceLogView_->setPlainText(text);
}

void MainWindow::updateModuleDetailPane() {
    renderDetailDocument(*moduleDetailTree_, modulesDetail_.header, modulesDetail_.title,
                         modulesDetail_.badges, modulesVm_.detailDocument());
    updateDetailCopyAction(moduleDetailTree_, modulesCopyValueAction_);
}

void MainWindow::updateUpdatesDetailPane() {
    renderDetailDocument(*updatesDetailTree_, updatesDetail_.header, updatesDetail_.title,
                         updatesDetail_.badges, updatesVm_.detailDocument());
    updateDetailCopyAction(updatesDetailTree_, updatesCopyValueAction_);
}

void MainWindow::updateSnapshotsDetailPane() {
    // Diff pane wins while it is open; it names the snapshot it belongs to so
    // moving the selection cannot silently re-label it.
    snapshotsDetailStack_->setCurrentWidget(
        snapshotDiffPaneRequested_ ? static_cast<QWidget*>(snapshotDiffView_)
                                   : static_cast<QWidget*>(snapshotsDetail_.container));
    if (snapshotDiffPaneRequested_) {
        QString text = QStringLiteral("Changes: current state -> snapshot %1\n\n")
                           .arg(QString::fromStdString(core::snapshotShortId(snapshotDiffForId_)));
        for (const std::string& line : snapshotsVm_.diffLines())
            text += QString::fromStdString(line) + QLatin1Char('\n');
        snapshotDiffView_->setPlainText(text);
    }

    // Durable recovery guidance for the last unconverged restore (snapshot-ui
    // spec). Empty ⇒ hidden, so a converged restore leaves no empty box.
    const auto guidance = snapshotsVm_.restoreGuidanceLines();
    QString guidanceText;
    for (const std::string& line : guidance)
        guidanceText += QString::fromStdString(line) + QLatin1Char('\n');
    snapshotGuidanceLabel_->setText(guidanceText.trimmed());
    snapshotGuidanceLabel_->setVisible(!guidance.empty());

    renderDetailDocument(*snapshotsDetailTree_, snapshotsDetail_.header, snapshotsDetail_.title,
                         snapshotsDetail_.badges, snapshotsVm_.detailDocument());
    updateDetailCopyAction(snapshotsDetailTree_, snapshotsCopyValueAction_);
}

QAction* MainWindow::copyDetailValueAction(int tab) const {
    switch (tab) {
        case kDevicesTab:
            return devicesCopyValueAction_;
        case kModulesTab:
            return modulesCopyValueAction_;
        case kUpdatesTab:
            return updatesCopyValueAction_;
        case kSnapshotsTab:
            return snapshotsCopyValueAction_;
        default:
            return nullptr;
    }
}

// NOLINTBEGIN(cppcoreguidelines-owning-memory)
MainWindow::DetailPanel MainWindow::makeDetailPanel(QAction*& copyActionOut,
                                                    bool includeDeviceIdCopy) {
    DetailPanel p;
    p.container = new QWidget;
    auto* layout = new QVBoxLayout(p.container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    p.header = new QWidget;
    auto* headerLayout = new QVBoxLayout(p.header);
    headerLayout->setContentsMargins(6, 4, 6, 4);
    headerLayout->setSpacing(2);

    p.title = new QLabel;
    p.title->setWordWrap(true);
    p.title->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont titleFont = p.title->font();
    titleFont.setBold(true);
    if (titleFont.pointSize() > 0) titleFont.setPointSize(titleFont.pointSize() + 1);
    p.title->setFont(titleFont);

    p.badges = new QLabel;
    p.badges->setWordWrap(true);
    {
        QPalette pal = p.badges->palette();
        pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
        p.badges->setPalette(pal);
    }

    headerLayout->addWidget(p.title);
    headerLayout->addWidget(p.badges);
    p.header->setVisible(false);

    p.tree = new QTreeWidget;
    configureDetailTree(p.tree, copyActionOut, includeDeviceIdCopy);

    layout->addWidget(p.header, 0);
    layout->addWidget(p.tree, 1);
    return p;
}

void MainWindow::configureDetailTree(QTreeWidget* tree, QAction*& copyActionOut,
                                     bool includeDeviceIdCopy) {
    tree->setColumnCount(2);
    tree->setHeaderLabels({QStringLiteral("Field"), QStringLiteral("Value")});
    tree->setRootIsDecorated(true);
    tree->setItemsExpandable(true);
    tree->setSelectionMode(QAbstractItemView::SingleSelection);
    tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree->setWordWrap(true);
    tree->setUniformRowHeights(false);

    copyActionOut = new QAction(QStringLiteral("Copy value"), tree);
    copyActionOut->setShortcut(QKeySequence::Copy);
    copyActionOut->setShortcutContext(Qt::WidgetShortcut);
    copyActionOut->setEnabled(false);
    connect(copyActionOut, &QAction::triggered, this,
            [this, tree] { copySelectedDetailValue(tree); });
    tree->addAction(copyActionOut);
    if (includeDeviceIdCopy && copyDeviceIdentityAction_ != nullptr) {
        tree->addAction(copyDeviceIdentityAction_);
    }
    tree->setContextMenuPolicy(Qt::ActionsContextMenu);
    connect(tree->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this, tree, copyActionOut] { updateDetailCopyAction(tree, copyActionOut); });
}
// NOLINTEND(cppcoreguidelines-owning-memory)

void MainWindow::updateDetailCopyAction(QTreeWidget* tree, QAction* copyAction) {
    if (tree == nullptr || copyAction == nullptr) return;
    const auto selectedItems = tree->selectedItems();
    const QVariant val =
        selectedItems.isEmpty() ? QVariant{} : selectedItems.front()->data(0, kCopyValueRole);
    copyAction->setEnabled(val.isValid() && !val.toString().isEmpty());
}

void MainWindow::copySelectedDetailValue(QTreeWidget* tree) {
    if (tree == nullptr) return;
    const auto selectedItems = tree->selectedItems();
    if (selectedItems.isEmpty()) return;
    const QVariant val = selectedItems.front()->data(0, kCopyValueRole);
    if (!val.isValid()) return;
    const QString text = val.toString();
    if (text.isEmpty()) return;
    if (QClipboard* cb = QGuiApplication::clipboard(); cb != nullptr) {
        cb->setText(text);
        showCopyStatus(QStringLiteral("Copied value."));
    }
}

void MainWindow::copySelectedDeviceIdentity() {
    const auto id = listVm_.selectedDeviceId();
    const auto device = id ? facade_.findById(*id) : std::nullopt;
    if (!device || device->nativeId.empty()) return;
    if (QClipboard* cb = QGuiApplication::clipboard(); cb != nullptr) {
        cb->setText(QString::fromStdString(device->nativeId));
        showCopyStatus(QStringLiteral("Copied device identity."));
    }
}

void MainWindow::showCopyStatus(const QString& message) {
    if (tabs_->currentIndex() == kUpdatesTab && !updatesVm_.installProgressText().empty()) return;
    statusBar()->showMessage(message, kCopyFeedbackMs);
}

void MainWindow::applyInitialSplitterSizes() {
    const int total = std::max(width(), minimumWidth());
    const int maxLeft = std::max(kMinListPaneWidth, total - kMinDetailPaneWidth);
    const int devicesLeft =
        std::clamp((total * kDevicesLeftPercent) / kPercentBase, kMinListPaneWidth, maxLeft);
    devicesSplitter_->setSizes({devicesLeft, std::max(kMinDetailPaneWidth, total - devicesLeft)});

    const QFontMetrics fm(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const int metricWidth = fm.horizontalAdvance(QString(kTabularTargetChars, QLatin1Char('M'))) +
                            kTabularChromeAllowance;
    const int tabularFloor =
        std::max(kMinListPaneWidth, (total * kTabularLeftFloorPercent) / kPercentBase);
    const int tabularLeft =
        std::clamp(std::max(metricWidth, tabularFloor), kMinListPaneWidth, maxLeft);
    const QList<int> tabularSizes{tabularLeft, std::max(kMinDetailPaneWidth, total - tabularLeft)};
    modulesSplitter_->setSizes(tabularSizes);
    updatesSplitter_->setSizes(tabularSizes);
    snapshotsSplitter_->setSizes(tabularSizes);
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    if (!initialSplittersApplied_) {
        initialSplittersApplied_ = true;
        applyInitialSplitterSizes();
    }
}

// The three widgets every availability banner row needs, wired identically:
// a sentence label, a checkable disclosure at the trailing edge, and the
// read-only region it reveals. A checkable button rather than a tooltip because
// a tooltip is pointer-only, so the diagnostic would be unreachable by keyboard
// and assistive technology.
// Same Qt parent-child ownership the constructor documents: every widget here
// is owned by the layout or the window that adopts it, which gsl::owner cannot
// model — see the NOLINT rationale on the constructor above.
// NOLINTBEGIN(cppcoreguidelines-owning-memory)
MainWindow::AvailabilityBanner MainWindow::makeAvailabilityBanner() {
    AvailabilityBanner b;
    b.label = new QLabel;
    // The banner row lives inside the splitter's fixed-width left column, so an
    // unwrapped sentence is clipped horizontally and readable only by scrolling
    // — which the Windows gate saw on Modules/Updates/Snapshots, where the
    // unsupported sentence IS the tab's content (task 12.4/12b). Wrapping is
    // what the diagnostic label below already does; the sentence gets the same.
    b.label->setWordWrap(true);
    b.details = new QToolButton;
    b.details->setCheckable(true);
    b.details->setText(QStringLiteral("Details ▾"));
    b.details->setAccessibleName(QStringLiteral("Backend diagnostics"));
    b.details->setAccessibleDescription(
        QStringLiteral("Show the raw diagnostic text for an unavailable backend"));
    b.details->setFocusPolicy(Qt::StrongFocus);  // in the tab order
    b.details->setVisible(false);
    b.diagnostic = new QLabel;
    b.diagnostic->setWordWrap(true);
    // Read-only, but selectable by keyboard as well as mouse so the text can be
    // read and copied without a pointer.
    b.diagnostic->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    b.diagnostic->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    b.diagnostic->setVisible(false);
    b.row = new QWidget;
    b.row->setAutoFillBackground(true);
    b.row->setBackgroundRole(QPalette::Window);
    auto* rowLayout = new QHBoxLayout(b.row);
    rowLayout->setContentsMargins(4, 2, 4, 2);
    rowLayout->addWidget(b.label, 1);
    rowLayout->addWidget(b.details, 0);
    return b;
}
// NOLINTEND(cppcoreguidelines-owning-memory)

// Devices and Modules carry the same devmgrd note the Snapshots page does: the
// daemon owns every mutation verb on both, so a user looking at dimmed controls
// is owed the reason on the tab they are standing on (§14 F1/F2). The words are
// the VM's, the role rides on weight and the glyph, never colour.
void MainWindow::updateDevicesBannerLabel() {
    const auto notes = listVm_.availabilityNotes();
    const bool degraded = !notes.empty();
    const bool warn = std::ranges::any_of(
        notes, [](const app::BackendNote& n) { return n.role == app::StatusSeverity::Warning; });
    std::string banner;
    for (const auto& n : notes) {
        if (!banner.empty()) banner += " | ";
        banner += n.text;
    }
    devicesBannerLabel_->setText(
        QString::fromStdString(degraded ? std::string("? ") + banner : banner));
    QFont font = devicesBannerLabel_->font();
    font.setBold(warn);
    devicesBannerLabel_->setFont(font);
    devicesBannerRow_->setVisible(degraded);
    devicesBannerLabel_->setVisible(degraded);  // healthy ⇒ no row at all, as in the TUI
    devicesDetailsButton_->setVisible(degraded);
    if (!degraded) devicesDetailsButton_->setChecked(false);
    updateDevicesDisclosure();
}

void MainWindow::updateDevicesDisclosure() {
    const auto lines = app::diagnosticLines(listVm_.availabilityNotes());
    QString text;
    for (const auto& line : lines) {
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += QString::fromStdString(line);
    }
    devicesDiagnosticLabel_->setText(text);
    const bool open = devicesDetailsButton_->isChecked() && !lines.empty();
    devicesDiagnosticLabel_->setVisible(open);
    devicesDetailsButton_->setText(open ? QStringLiteral("Details ▴")
                                        : QStringLiteral("Details ▾"));
}

// ModulesVM::bannerLine() carries text AND severity from one read — the seam
// task 7.1 built. The GUI used to take the plain banner() string, so the role
// never arrived and the glyph, the weight and the disclosure were all missing.
void MainWindow::updateModulesBannerLabel() {
    const app::BannerLine line = modulesVm_.bannerLine();
    const bool degraded = !modulesVm_.availabilityNotes().empty();
    bannerLabel_->setText(
        QString::fromStdString(degraded ? std::string("? ") + line.text : line.text));
    QFont font = bannerLabel_->font();
    font.setBold(line.severity == app::StatusSeverity::Warning);
    bannerLabel_->setFont(font);
    modulesBannerRow_->setVisible(!line.text.empty() || degraded);
    bannerLabel_->setVisible(!line.text.empty());
    modulesDetailsButton_->setVisible(degraded);
    if (!degraded) modulesDetailsButton_->setChecked(false);
    updateModulesDisclosure();
}

void MainWindow::updateModulesDisclosure() {
    const auto lines = app::diagnosticLines(modulesVm_.availabilityNotes());
    QString text;
    for (const auto& line : lines) {
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += QString::fromStdString(line);
    }
    modulesDiagnosticLabel_->setText(text);
    const bool open = modulesDetailsButton_->isChecked() && !lines.empty();
    modulesDiagnosticLabel_->setVisible(open);
    modulesDetailsButton_->setText(open ? QStringLiteral("Details ▴")
                                        : QStringLiteral("Details ▾"));
}

// The counts banner is empty exactly when the store is empty, and the list's
// "(no snapshots)" placeholder is then the single empty indicator (pass-2 bug
// B4) — hide the label rather than reserve a blank row for it, matching how the
// TUI drops the banner row and how the durable request banner above behaves.
void MainWindow::updateSnapshotsBannerLabel() {
    const auto notes = snapshotsVm_.availabilityNotes();
    const bool degraded = !notes.empty();
    const bool warn = std::ranges::any_of(
        notes, [](const app::BackendNote& n) { return n.role == app::StatusSeverity::Warning; });
    const std::string banner = snapshotsVm_.banner();
    // Same treatment as the Updates banner: weight and the "unavailable" glyph
    // carry the role, never colour (docs/DESIGN.md §9 GUI colour exception).
    snapshotsBannerLabel_->setText(
        QString::fromStdString(degraded ? std::string("? ") + banner : banner));
    QFont font = snapshotsBannerLabel_->font();
    font.setBold(warn);
    snapshotsBannerLabel_->setFont(font);
    snapshotsBannerRow_->setVisible(!banner.empty() || degraded);
    snapshotsBannerLabel_->setVisible(!banner.empty());
    snapshotsDetailsButton_->setVisible(degraded);
    if (!degraded) snapshotsDetailsButton_->setChecked(false);  // no stale region left open
    updateSnapshotsDisclosure();
}

void MainWindow::updateSnapshotsDisclosure() {
    const auto lines = app::diagnosticLines(snapshotsVm_.availabilityNotes());
    QString text;
    for (const auto& line : lines) {
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += QString::fromStdString(line);
    }
    snapshotsDiagnosticLabel_->setText(text);
    const bool open = snapshotsDetailsButton_->isChecked() && !lines.empty();
    snapshotsDiagnosticLabel_->setVisible(open);
    snapshotsDetailsButton_->setText(open ? QStringLiteral("Details ▴")
                                          : QStringLiteral("Details ▾"));
}

// The Updates banner and its disclosure.
//
// The words are UpdatesVM's — the GUI adds no wording of its own. Role is
// carried by WEIGHT and the documented "unavailable" glyph, never by colour:
// docs/DESIGN.md §9's GUI colour exception stands, so a degraded backend has to
// be identifiable with the palette untouched.
void MainWindow::updateUpdatesBannerLabel() {
    const auto notes = updatesVm_.availabilityNotes();
    const bool degraded = !notes.empty();
    const bool warn = std::ranges::any_of(
        notes, [](const app::BackendNote& n) { return n.role == app::StatusSeverity::Warning; });
    const std::string banner = updatesVm_.banner();
    updatesBannerLabel_->setText(
        QString::fromStdString(degraded ? std::string("? ") + banner : banner));
    QFont font = updatesBannerLabel_->font();
    font.setBold(warn);
    updatesBannerLabel_->setFont(font);
    updatesBannerRow_->setVisible(!banner.empty() || degraded);
    updatesBannerLabel_->setVisible(!banner.empty());
    updatesDetailsButton_->setVisible(degraded);
    // A backend that recovered must not leave a stale region open behind it.
    if (!degraded) updatesDetailsButton_->setChecked(false);
    updateAvailabilityDisclosure();
}

void MainWindow::updateAvailabilityDisclosure() {
    const auto lines = app::diagnosticLines(updatesVm_.availabilityNotes());
    QString text;
    for (const auto& line : lines) {
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += QString::fromStdString(line);
    }
    updatesDiagnosticLabel_->setText(text);
    const bool open = updatesDetailsButton_->isChecked() && !lines.empty();
    updatesDiagnosticLabel_->setVisible(open);
    updatesDetailsButton_->setText(open ? QStringLiteral("Details ▴")
                                        : QStringLiteral("Details ▾"));
}

void MainWindow::updateRequestBannerLabel() {
    const std::string banner = updatesVm_.requestBanner();
    requestBannerLabel_->setText(QString::fromStdString(banner));
    requestBannerLabel_->setVisible(!banner.empty());  // durable until dismiss (spec §9)
}

void MainWindow::pruneAndPushPending(std::future<void> f) {
    // Drop already-completed handles so pending_ stays bounded over a long
    // session, then keep the new one — same discipline as gui_app.cpp's
    // pruneAndPush, scoped to this window's own Updates-action futures.
    std::erase_if(pending_, [](const std::future<void>& g) {
        return g.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    pending_.push_back(std::move(f));
}

void MainWindow::updateStatusBar() {
    // Review finding I-1 (DESIGN.md §9 Task feedback: status bar == persistent
    // bottom status line): mirror tui_app.cpp's updatesStatusLine() precedence
    // exactly — while on the Updates tab, the durable install-progress text
    // (spec §5.5) wins over the shared status line whenever it is non-empty,
    // so a firmware flash stays visible for its whole (potentially minutes-
    // long) duration instead of only at completion. Both surfaces read the
    // identical VM-owned string — no GUI-side wording.
    if (tabs_->currentIndex() == 2) {
        const auto progress = updatesVm_.installProgressText();
        if (!progress.empty()) {
            statusBar()->showMessage(QString::fromStdString(progress));
            return;
        }
    }
    statusBar()->showMessage(QString::fromStdString(statusVm_.text()));
}

// The single owner of every toolbar action's presentation. It reads only state
// the ViewModels and BackendStatusVM have already resolved for this frame — no
// sysfs, libkmod, D-Bus or filesystem work happens here, and no wording is
// authored that a VM or the availability banner already owns.
void MainWindow::updateActionPresentation() {
    const int tab = tabs_->currentIndex();
    // First: which verbs are even on offer. A verb from another tab is absent,
    // which is what lets `disabled` below keep its single meaning.
    applyTabVisibility(tab);
    // Every verb below reaches the system through devmgrd. While it cannot be
    // reached they stay VISIBLE and become disabled with the reason attached
    // (docs/DESIGN.md §5.3: hide only what cannot apply to the object at all;
    // explain everything else). The reason is the SHARED sentence, escalated by
    // noteFor(..., blocksAttemptedVerb) — a control never authors its own
    // wording for a state the banner already names.
    const auto blocked =
        facade_.backendStatus().noteFor(core::BackendId::Devmgrd, /*blocksAttemptedVerb=*/true);
    const QString blockedReason = blocked ? QString::fromStdString(blocked->text) : QString{};
    const bool daemonUp = !blocked.has_value();

    // Refresh re-reads the device list, so it belongs to Devices and to no other
    // tab — it used to fire from all four and refresh a view the user was not
    // looking at. A read stays usable while the daemon is degraded (§6), so it is
    // deliberately not gated on daemonUp.
    refreshAction_->setEnabled(tab == kDevicesTab);

    const bool onModules = tab == kModulesTab;
    gateOnDaemon(loadModuleAction_, onModules, daemonUp, blockedReason);
    const bool moduleSelected = modulesVm_.selectedModule().has_value();
    gateOnDaemon(unloadModuleAction_, onModules && moduleSelected, daemonUp, blockedReason);
    if (daemonUp && onModules && !moduleSelected) {
        unloadModuleAction_->setToolTip(QStringLiteral("Select a module to unload."));
    }

    const bool onUpdates = tab == kUpdatesTab;
    const bool installBusy = updatesVm_.installInProgress();
    const bool canInstall = onUpdates && !installBusy && updatesVm_.selectedInstall().has_value();
    installUpdateAction_->setEnabled(canInstall);
    if (installBusy) {
        installUpdateAction_->setToolTip(QStringLiteral(
            "Firmware installation in progress — do not disconnect or start another update."));
    } else if (!canInstall) {
        installUpdateAction_->setToolTip(
            QStringLiteral("Select an updatable component with a local firmware cabinet."));
    } else {
        installUpdateAction_->setToolTip({});
    }
    refreshUpdatesAction_->setEnabled(onUpdates && !installBusy);
    dismissRequestAction_->setEnabled(onUpdates && !updatesVm_.requestBanner().empty());

    // Snapshot verbs are gated to the Snapshots tab AND disabled with an
    // explicit tooltip when no valid target snapshot is selected (empty store,
    // placeholder row, corrupt/unsupported snapshot).
    const bool onSnapshots = tab == kSnapshotsTab;
    const bool hasSnapshot = snapshotsVm_.selectedSnapshotId().has_value();
    const bool canRestore =
        snapshotsVm_.selectedRestore().has_value() && !pendingPreviewRestoreId_.has_value();
    const bool canDelete = snapshotsVm_.selectedDelete().has_value();
    gateOnDaemon(createSnapshotAction_, onSnapshots, daemonUp, blockedReason);
    if (daemonUp && onSnapshots) createSnapshotAction_->setToolTip({});
    gateOnDaemon(restoreSnapshotAction_, onSnapshots && canRestore, daemonUp, blockedReason);
    if (daemonUp && onSnapshots) {
        if (pendingPreviewRestoreId_.has_value()) {
            restoreSnapshotAction_->setToolTip(QStringLiteral("Computing restore preview…"));
        } else if (!hasSnapshot) {
            restoreSnapshotAction_->setToolTip(QStringLiteral("Select a snapshot to restore."));
        } else if (!canRestore) {
            restoreSnapshotAction_->setToolTip(QStringLiteral(
                "Selected snapshot is corrupt or unsupported and cannot be restored."));
        } else {
            restoreSnapshotAction_->setToolTip({});
        }
    }
    gateOnDaemon(deleteSnapshotAction_, onSnapshots && canDelete, daemonUp, blockedReason);
    if (daemonUp && onSnapshots) {
        if (!hasSnapshot) {
            deleteSnapshotAction_->setToolTip(QStringLiteral("Select a snapshot to delete."));
        } else if (!canDelete) {
            deleteSnapshotAction_->setToolTip(
                QStringLiteral("Selected snapshot cannot be deleted."));
        } else {
            deleteSnapshotAction_->setToolTip({});
        }
    }
    // Diff is an IPC read (also the daemon's); allow toggling OFF even if selection moved.
    const bool canDiff = hasSnapshot || snapshotDiffPaneRequested_;
    gateOnDaemon(diffSnapshotAction_, onSnapshots && canDiff, daemonUp, blockedReason);
    if (daemonUp && onSnapshots) {
        diffSnapshotAction_->setToolTip(
            canDiff ? QString{}
                    : QStringLiteral("Select a snapshot to compare against current state."));
    }
    // History is a local view toggle over rows already on screen — it needs no
    // daemon, so a degraded daemon must not disable it.
    historySnapshotAction_->setEnabled(onSnapshots);

    updateDeviceVerbEnablement(daemonUp, blockedReason);
    // Last: the group rules only make sense once every visibility above is
    // settled, or a separator would be revealed next to a verb about to vanish.
    updateToolbarSeparators();
    toolbar_->updateGeometry();
}

// A verb owned by another tab is HIDDEN, not greyed (docs/DESIGN.md §5.3): with
// fourteen verbs standing on every tab, `disabled` meant both "wrong tab" and
// "applies here, cannot run right now", and the second — the one carrying the
// shared unavailability sentence and the guard reasons — was the one that lost.
// The owning tab was recorded on each action at construction, so this pass needs
// no table of its own and cannot miss a verb that was added later.
void MainWindow::applyTabVisibility(int tab) {
    for (QAction* action : toolbar_->actions()) {
        if (action->isSeparator()) continue;
        action->setVisible(action->data().toInt() == tab);
    }
    // The one verb whose object can be missing while its own tab is active: with
    // no dismissible request there is nothing to dismiss, which is exactly the
    // §5.3 case where hiding is right rather than explaining. The condition is
    // the VM's own — the GUI derives no rule here. Skipped outright when the
    // platform excluded the verb, so a request arriving can never resurrect it.
    if (tab == kUpdatesTab && dismissRequestAction_->data().toInt() != kNoTab)
        dismissRequestAction_->setVisible(!updatesVm_.requestBanner().empty());
}

// A separator earns its pixels only between two visible actions. Revealing one
// when the NEXT visible action arrives handles the leading, trailing and doubled
// cases in a single pass, without this function knowing which tab is active or
// which groups it shows.
//
// That is also what makes it survive platform exclusion (gui-presentation, "No
// separators survive an emptied toolbar"): a verb the platform does not
// implement is never added to the toolbar, so its group collapses to adjacent
// separators, which this pass leaves hidden exactly as it leaves a doubled pair
// hidden. When every verb on a tab is excluded, no action is ever visible,
// `sawVisible` stays false, and not one separator is revealed.
void MainWindow::updateToolbarSeparators() {
    QAction* pending = nullptr;  // last separator seen after a visible action
    bool sawVisible = false;
    for (QAction* action : toolbar_->actions()) {
        if (action->isSeparator()) {
            action->setVisible(false);
            if (sawVisible) pending = action;
            continue;
        }
        if (!action->isVisible()) continue;
        if (pending != nullptr) {
            pending->setVisible(true);
            pending = nullptr;
        }
        sawVisible = true;
    }
}

// The Devices-tab half: toggle/unbind/bind depend on the SELECTED device, so
// they need the findById()/canDisable() probes the other tabs must not pay for
// (T1 F-1 gating). Split out of updateActionPresentation so each half stays
// readable — and under the analyzer's complexity threshold — on its own.
void MainWindow::updateDeviceVerbEnablement(bool daemonUp, const QString& blockedReason) {
    const auto id = listVm_.selectedDeviceId();
    const auto device =
        (tabs_->currentIndex() == kDevicesTab && id) ? facade_.findById(*id) : std::nullopt;
    if (copyDeviceIdentityAction_ != nullptr) {
        const auto anySelectedDev = id ? facade_.findById(*id) : std::nullopt;
        copyDeviceIdentityAction_->setEnabled(anySelectedDev.has_value() &&
                                              !anySelectedDev->nativeId.empty());
    }
    if (!device) {  // not on the Devices tab, or no device selected
        const QString reason = !daemonUp ? blockedReason : QStringLiteral("Select a device first.");
        toggleAction_->setEnabled(false);
        toggleAction_->setText(QStringLiteral("Disable"));
        toggleAction_->setToolTip(reason);
        unbindAction_->setEnabled(false);
        unbindAction_->setToolTip(reason);
        bindAction_->setEnabled(false);
        bindAction_->setToolTip(reason);
        return;
    }
    const auto guardVerdict = facade_.canDisable(*id);
    const std::string displayName = core::displayDeviceName(*device);

    // Unbind carries the exact same critical-device risk as Disable (and
    // devmgrd enforces the identical guard in RequestProcessor::unbindDriver).
    if (!guardVerdict.allowed) {
        unbindAction_->setEnabled(false);
        unbindAction_->setToolTip(
            QString::fromStdString("cannot unbind " + displayName + ": " + guardVerdict.reason));
    } else {
        gateOnDaemon(unbindAction_, true, daemonUp, blockedReason);
        if (daemonUp) unbindAction_->setToolTip({});
    }

    // Bind is an additive/recovery operation (e.g. rebinding an unbound
    // driver); it stays available when the daemon is up, with an explicit note
    // on essential devices already bound to a driver.
    gateOnDaemon(bindAction_, true, daemonUp, blockedReason);
    if (daemonUp) {
        if (!guardVerdict.allowed && device->boundDriver.has_value() &&
            !device->boundDriver->empty()) {
            bindAction_->setToolTip(
                QStringLiteral("Advanced: bind a driver (essential device — active driver is "
                               "protected from unbind)"));
        } else {
            bindAction_->setToolTip({});
        }
    }

    const bool enable = device->status == core::DeviceStatus::Disabled;
    toggleAction_->setText(enable ? QStringLiteral("Enable") : QStringLiteral("Disable"));
    if (!enable) {
        // Advisory only — devmgrd re-checks authoritatively on every request.
        // A guard refusal outranks the availability note: it is the more
        // specific reason, and it is the one that survives the daemon coming
        // back.
        if (!guardVerdict.allowed) {
            toggleAction_->setEnabled(false);
            toggleAction_->setToolTip(QString::fromStdString("cannot disable " + displayName +
                                                             ": " + guardVerdict.reason));
            return;
        }
        gateOnDaemon(toggleAction_, true, daemonUp, blockedReason);
        if (daemonUp) toggleAction_->setToolTip({});
        return;
    }
    gateOnDaemon(toggleAction_, true, daemonUp, blockedReason);
    if (daemonUp) toggleAction_->setToolTip({});
}

// A daemon-backed verb stays VISIBLE and becomes disabled with the SHARED
// sentence attached (docs/DESIGN.md §5.3: hide only what cannot apply to the
// object at all; explain everything else). A control never authors its own
// wording for a state the banner already names.
void MainWindow::gateOnDaemon(QAction* action, bool enabled, bool daemonUp,
                              const QString& blockedReason) {
    action->setEnabled(enabled && daemonUp);
    if (!daemonUp) action->setToolTip(blockedReason);
}

// Quit guard (spec §5.5): a firmware flash left running in the fwupd daemon
// is NOT cancelled by closing the window, so ask before doing that silently.
void MainWindow::closeEvent(QCloseEvent* event) {
    if (facade_.installActive()) {
        const auto prompt =
            tr("Firmware flash continues in the fwupd daemon; closing "
               "does NOT cancel it. Quit anyway?");
        const bool quit = actions_.confirmQuit ? actions_.confirmQuit(prompt)
                                               : QMessageBox::question(this, tr("Confirm"),
                                                                       prompt) == QMessageBox::Yes;
        if (!quit) {
            event->ignore();
            return;
        }
    }
    QMainWindow::closeEvent(event);
}

}  // namespace devmgr::gui
