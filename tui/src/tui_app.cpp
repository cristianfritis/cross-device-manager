#include "tui/src/tui_app.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <functional>
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/terminal.hpp>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_detail_vm.hpp"
#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/app/device_log_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/app/hotplug_service.hpp"
#include "devmgr/app/modules_vm.hpp"
#include "devmgr/app/snapshots_vm.hpp"
#include "devmgr/app/status_line_vm.hpp"
#include "devmgr/app/updates_vm.hpp"
#include "devmgr/core/device_grouping.hpp"
#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/events.hpp"
#include "devmgr/pal/platform_backends.hpp"
#include "devmgr/runtime/delayed_scheduler.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "tui/src/ftxui_ui_dispatcher.hpp"
#include "tui/src/key_routing.hpp"
#include "tui/src/render_util.hpp"
#include "tui/src/selection.hpp"
#include "tui/src/state_roles.hpp"
#include "tui/src/views/detail_pane.hpp"
#include "tui/src/views/devices_view.hpp"
#include "tui/src/views/min_size.hpp"
#include "tui/src/views/modules_view.hpp"
#include "tui/src/views/pane_layout.hpp"
#include "tui/src/views/snapshots_view.hpp"
#include "tui/src/views/updates_view.hpp"

namespace devmgr::tui {

namespace {
// Waits for every in-flight refresh future to complete. Shared by the
// exception-teardown path and the normal-path teardown so no scheduler-
// thread refresh can publish into a ViewModel that is mid-destruction.
void drainPending(std::vector<std::future<void>>& pending) {
    for (auto& f : pending) {
        if (f.valid()) f.wait();
    }
}

}  // namespace

// runTuiApp is the top-level FTXUI event-loop composition — component tree,
// keybindings, and state wiring for the whole app. Like gui/main_window.cpp's
// constructor (its GUI sibling, suppressed the same way) it is irreducibly large
// by nature; the render logic it drives is already extracted into pure functions
// under tui/src/views/*. Suppress size/complexity here rather than fragment the
// event loop into artificial helpers that only obscure control flow.
// NOLINTBEGIN(readability-function-cognitive-complexity,readability-function-size)
int runTuiApp(bool selfTest, const Theme& theme) {
    using namespace ftxui;

    runtime::EventBus bus;
    runtime::TaskScheduler scheduler;
    runtime::DelayedScheduler delayed;

    // The one place a platform enters this program. `backends` OWNS every
    // implementation; declaring it here keeps the teardown contract identical
    // to runGuiApp() — destroyed after the VMs, the facade and HotplugService,
    // and before the schedulers and the bus the backends were handed.
    pal::BackendOptions backendOptions;
    backendOptions.eventBus = &bus;
    auto backends = pal::PlatformBackends::create(backendOptions);
    if (!backends) {
        // No screen, no threads, nothing wired — fail before the alternate
        // screen buffer is ever entered, so the message stays readable.
        std::cerr << "devmgr-tui: cannot start: " << backends.error().message << "\n";
        return 1;
    }
    const pal::BackendSet& backendSet = (*backends)->backends();

    app::DeviceService service(bus);
    app::ApplicationFacade facade(backendSet, (*backends)->capabilities(), scheduler, bus, service);
    app::HotplugService hotplug(backendSet.hotplug, service, delayed);  // 250 ms default window

    auto screen = ScreenInteractive::Fullscreen();
    FtxuiUiDispatcher dispatcher(screen);
    app::DeviceListVM listVm(facade, bus, dispatcher);
    app::DeviceDetailVM detailVm(facade);
    app::StatusLineVM statusVm(bus, delayed, dispatcher);
    app::ModulesVM modulesVm(facade, bus, scheduler, dispatcher);
    app::UpdatesVM updatesVm(facade, bus, dispatcher);
    app::SnapshotsVM snapshotsVm(facade, bus, dispatcher);
    app::DeviceLogVM deviceLogVm(facade, dispatcher);

    // Keep every refresh future alive so we can wait on them before teardown
    // (see the note after screen.Loop()).
    std::vector<std::future<void>> pending;

    struct PendingConfirm {  // y/n: device toggle, unbind, module unload
        std::function<void()> onYes;
        std::string prompt;
    };
    std::optional<PendingConfirm> confirm;
    struct PendingText {  // typed input: load module / bind driver
        std::function<void(const std::string&)> onSubmit;
        std::string prompt;
        std::string buffer;
    };
    std::optional<PendingText> textPrompt;
    // Restore preview (snapshot-ui spec): replaces the plain y/n confirm for
    // restore. Modal like the others — it renders over the tab body and
    // swallows unrelated input — but multi-line, because it carries the diff,
    // the selected/current/last-good markers and the convergence note.
    struct PendingPreview {
        std::function<void()> onConfirm;
    };
    std::optional<PendingPreview> preview;
    // The status row's text and its valence are decided together (§4.1): an
    // active modal is an interactive prompt and shows neutral; otherwise the
    // ViewModel-owned message carries its own severity. One function, so the two
    // can never drift into disagreeing about which source the row is showing.
    auto statusRow = [&]() -> StatusRow {
        if (textPrompt) return {.text = textPrompt->prompt + textPrompt->buffer + "_"};
        if (confirm) return {.text = confirm->prompt};
        if (preview) return {.text = "restore this snapshot? (y/n)"};
        return composeStatus({{statusVm.text(), statusVm.severity()}});
    };

    auto prunePending = [&] {
        std::erase_if(pending, [](const std::future<void>& f) {
            return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
    };

    // After a successful mutation, refresh so DeviceStatus mirrors sysfs again.
    // The handler runs on a scheduler worker; `pending` is UI-thread state, so
    // hop through the dispatcher (drained on the UI thread via Event::Custom).
    auto refreshOnTaskDone =
        bus.subscribe<core::TaskCompletedEvent>([&](const core::TaskCompletedEvent& e) {
            if (!e.ok) return;
            dispatcher.post([&] {
                prunePending();
                pending.push_back(facade.refresh());
            });
        });

    int leftPaneDelta = 0;
    auto clampPaneWidth = [&](int base) {
        const int cols = screen.dimx();
        if (cols <= 0) return std::max(28, base + leftPaneDelta);
        const int maxLeft = std::max(28, cols - 28);
        return std::clamp(base + leftPaneDelta, 28, maxLeft);
    };
    auto devicesPaneWidth = [&] {
        return clampPaneWidth(views::devicesLeftPaneWidth(screen.dimx()));
    };
    auto widePaneWidth = [&] { return clampPaneWidth(views::wideLeftPaneWidth(screen.dimx())); };

    std::string filter;
    const std::string deviceFilterPlaceholder = "filter devices" + std::string(theme.ellipsis());
    InputOption inputOpt;
    inputOpt.content = &filter;
    inputOpt.placeholder = deviceFilterPlaceholder;
    inputOpt.on_change = [&] { listVm.setFilter(filter); };
    auto searchInput = Input(inputOpt);

    bool detailFocused = false;
    int deviceDetailScroll = 0;
    int moduleDetailScroll = 0;
    int updatesDetailScroll = 0;
    int snapshotsDetailScroll = 0;
    int activeTab = 0;  // 0 = devices, 1 = modules, 2 = updates, 3 = snapshots

    auto detailInteriorWidth = [&](int tab) {
        const Dimensions term = Terminal::Size();
        const int leftW = tab == 0 ? devicesPaneWidth() : widePaneWidth();
        // Two border columns per pane (left + detail).
        return std::max(1, term.dimx - leftW - 4);
    };
    auto detailViewportHeight = [&](int tab) {
        const Dimensions term = Terminal::Size();
        // Tab bar (1) + legend (1) + hsep (1) + detail borders (2) + status (1) = 6,
        // plus 1-2 rows for banners when present.
        const int chrome = (tab == 2) ? 8 : 7;
        return std::max(1, term.dimy - chrome);
    };

    // Declared before the option so the entry transform can ask the menu whether
    // it owns the keyboard (B1); assigned immediately below.
    Component deviceMenu;
    MenuOption deviceMenuOpt = MenuOption::Vertical();
    deviceMenuOpt.entries_option.transform = [&](const EntryState& s) {
        // B1: every selection signal keys off the selected index and the list's
        // own focus, never off FTXUI's focused entry (the mouse moves that one
        // independently of `selected`, which is what split the marker, the bar
        // and the detail pane across three rows in pass 1).
        const bool listFocused = deviceMenu->Focused() && !detailFocused;
        // Group headers and feedback messages ("(no devices)" / "No devices
        // match ...") carry no status and are never selectable: mute them
        // (§4.3), add no glyph, never show the cursor on them (B3), and never
        // horizontally reveal/scroll them — elide them statically in place.
        if (listVm.isHeader(s.index)) {
            std::string headerText = render::formatChrome(s.label, theme);
            if (const auto heading = listVm.groupHeadingForRow(s.index)) {
                const bool collapsed = listVm.isGroupCollapsed(*heading);
                const std::string marker = theme.asciiBorders() ? (collapsed ? "[+] " : "[-] ")
                                                                : (collapsed ? "▸ " : "▾ ");
                headerText = marker + headerText;
            }
            return views::renderDeviceRow(headerText, /*selected=*/false, listFocused, std::nullopt,
                                          Role::Muted, theme);
        }
        // DeviceListVM prefixes device rows with "  " (plus 2 spaces per
        // Connection depth). Degrade only UI chrome separators while keeping
        // hardware names verbatim, and show tree branches for nested children.
        const int depth = listVm.depthForRow(s.index);
        std::string raw = s.label.starts_with("  ") ? s.label.substr(2) : s.label;
        if (depth > 0) {
            const std::size_t extraIndent = static_cast<std::size_t>(depth) * 2;
            if (raw.size() >= extraIndent) raw = raw.substr(extraIndent);
            const std::string branch = theme.asciiBorders() ? "|- " : "└─ ";
            raw = std::string(static_cast<std::size_t>(depth - 1) * 2, ' ') + branch + raw;
        }
        const std::string label = render::formatChrome(raw, theme);
        const auto status = listVm.statusForRow(s.index);
        return views::renderDeviceRow(label, s.active, listFocused, glyphForDeviceStatus(status),
                                      roleForDeviceStatus(status), theme,
                                      badgeForCriticality(listVm.criticalityForRow(s.index)));
    };
    deviceMenu = Menu(&listVm.rowsRef(), &listVm.selectedRef(), deviceMenuOpt);

    auto leftPane = Container::Vertical({searchInput, deviceMenu});

    // Detail-pane render cache: FTXUI re-renders after every event (mouse moves
    // included), but the detail content can only change when the selection
    // moves or a model update arrives via Event::Custom. Rebuilding lines()
    // per frame copies the selected Device (properties map included) out of
    // the model every time — cache until selection or model changes instead.
    std::optional<core::DeviceId> detailForId;
    app::DetailDocument detailDoc;
    bool detailDirty = true;
    bool deviceLogView = false;
    std::optional<core::DeviceId> deviceLogForId;

    auto detailRenderer = Renderer([&] {
        if (deviceLogView && deviceLogForId) {
            const auto shown = facade.findById(*deviceLogForId);
            const std::string title =
                "Kernel log — " +
                (shown ? core::displayDeviceName(*shown) : deviceLogForId->value) +
                "  (L=close, r=refresh)";
            Elements els;
            els.push_back(render::elidedText(title, theme) | bold);
            els.push_back(render::hsep(theme));
            els.push_back(views::renderWrappedLines(
                deviceLogVm.displayLines(),
                {.scrollOffset = deviceDetailScroll, .interiorWidth = detailInteriorWidth(0)},
                theme));
            return vbox(std::move(els)) | flex;
        }
        const auto id = listVm.selectedDeviceId();
        if (detailDirty || id != detailForId) {
            if (id != detailForId) deviceDetailScroll = 0;
            detailDoc = detailVm.detailDocument(id);
            detailForId = id;
            detailDirty = false;
        }
        return views::renderDetailDocument(detailDoc,
                                           {.scrollOffset = deviceDetailScroll,
                                            .focused = detailFocused && activeTab == 0,
                                            .interiorWidth = detailInteriorWidth(0),
                                            .viewportHeight = detailViewportHeight(0)},
                                           theme);
    });

    auto layout = Container::Horizontal({leftPane, detailRenderer});

    Component modulesMenu;  // declared first for the B1 focus query, assigned below
    MenuOption modulesMenuOpt = MenuOption::Vertical();
    modulesMenuOpt.entries_option.transform = [&](const EntryState& s) {
        // Colour by signature state; the "yes/NO/…" cell already in the row is the
        // paired non-colour signal (§10), so no glyph is added. A row with no
        // signature state is the placeholder — never the cursor (B3).
        const auto sig = modulesVm.signedForRow(s.index);
        const bool selected = s.active && sig.has_value();
        // R4: the criticality badge is its own element with its own warning
        // role, so it never recolours the signature cell inside the label.
        const auto badge = badgeForCriticality(modulesVm.criticalityForRow(s.index));
        return views::renderModuleRow(render::formatChrome(s.label, theme), selected,
                                      modulesMenu->Focused() && !detailFocused,
                                      roleForSignature(sig), theme, badge);
    };
    modulesMenu = Menu(&modulesVm.rowsRef(), &modulesVm.selectedRef(), modulesMenuOpt);
    std::string bannerText;  // computed on tab entry — banner() reads sysfs, never per frame
    // Backend availability for the Updates banner, recomputed with bannerText at
    // the same points (never in Render()). The role and glyph come FROM the VM;
    // the render path never inspects the banner string to decide how loud it is.
    std::optional<Role> modulesBannerRole;  // supplied by ModulesVM, never parsed back out
    std::optional<Role> updatesBannerRole;
    std::optional<render::Glyph> updatesBannerGlyph;
    std::vector<std::string> updatesDiagnostics;
    bool showDiagnostics = false;  // `i` toggle; inert while updatesDiagnostics is empty
    // devmgrd's note, read from the shared Devmgrd status source via
    // DeviceListVM::availabilityNotes() — NEVER from snapshotsVm, so an
    // unsupported Snapshots feature on a healthy-daemon host cannot mask daemon
    // health or emit a false daemon warning on Devices/Modules.
    std::optional<Role> daemonBannerRole;
    std::optional<render::Glyph> daemonBannerGlyph;
    std::vector<std::string> daemonDiagnostics;
    std::string daemonSentence;  // "" while devmgrd is serving
    // Snapshots carries its own note (either Snapshots unsupported at Info or
    // Devmgrd unreachable/degraded at Warning).
    std::optional<Role> snapshotsBannerRole;
    std::optional<render::Glyph> snapshotsBannerGlyph;
    std::vector<std::string> snapshotsDiagnostics;
    auto refreshDaemonNote = [&] {
        const auto devmgrdNotes = listVm.availabilityNotes();
        daemonDiagnostics = app::diagnosticLines(devmgrdNotes);
        if (devmgrdNotes.empty()) {
            daemonBannerRole.reset();
            daemonBannerGlyph.reset();
            daemonSentence.clear();
        } else {
            daemonSentence = devmgrdNotes.front().text;
            daemonBannerRole = roleForSeverity(devmgrdNotes.front().role);
            daemonBannerGlyph = render::Glyph::Unavailable;
        }
        const auto snapNotes = snapshotsVm.availabilityNotes();
        snapshotsDiagnostics = app::diagnosticLines(snapNotes);
        if (snapNotes.empty()) {
            snapshotsBannerRole.reset();
            snapshotsBannerGlyph.reset();
        } else {
            snapshotsBannerRole = roleForSeverity(snapNotes.front().role);
            snapshotsBannerGlyph = render::Glyph::Unavailable;
        }
    };
    // The TUI half of the GUI's gateOnDaemon (gui/src/main_window.cpp): every verb
    // that reaches the system through devmgrd cannot run while devmgrd is not
    // answering, so its key refuses HERE rather than dispatching a request that
    // will fail deep in the privileged channel and surface a lower-level error
    // instead of the shared sentence. Without this the two surfaces disagreed
    // about the SAME state — the toolbar disabled the verb and named the reason,
    // while the key still fired (task 11.4).
    //
    // The refusal renders the shared sentence VERBATIM, escalated by
    // noteFor(..., blocksAttemptedVerb) exactly as the toolbar's disabled-reason
    // is, so a key never authors its own wording for a state the banner already
    // names (docs/DESIGN.md §5.3). A guard verdict is checked BEFORE this at
    // every call site that has one: it is the more specific reason, and it is
    // the one that survives the daemon coming back.
    //
    // Returns true when the verb was refused, in which case the key is handled.
    // Reads only: this is what a legend entry would look like greyed out, and a
    // legend line cannot grey one entry.
    auto refusedByDaemon = [&] {
        const auto blocked = facade.backendStatus().noteFor(core::BackendId::Devmgrd,
                                                            /*blocksAttemptedVerb=*/true);
        if (!blocked) return false;
        bus.publish(
            core::TaskCompletedEvent{.taskId = "guard", .ok = false, .message = blocked->text});
        return true;
    };
    auto refreshUpdatesBanner = [&] {
        bannerText = updatesVm.banner();
        const auto notes = updatesVm.availabilityNotes();
        updatesDiagnostics = app::diagnosticLines(notes);
        if (notes.empty()) {
            updatesBannerRole.reset();
            updatesBannerGlyph.reset();
            showDiagnostics = false;  // nothing left to reveal; don't leave a stale region open
            return;
        }
        const bool warn = std::ranges::any_of(notes, [](const app::BackendNote& n) {
            return n.role == app::StatusSeverity::Warning;
        });
        updatesBannerRole =
            roleForSeverity(warn ? app::StatusSeverity::Warning : app::StatusSeverity::Info);
        updatesBannerGlyph = render::Glyph::Unavailable;
    };
    std::string moduleFilter;
    const std::string moduleFilterPlaceholder = "filter modules" + std::string(theme.ellipsis());
    InputOption modFilterOpt;
    modFilterOpt.content = &moduleFilter;
    modFilterOpt.placeholder = moduleFilterPlaceholder;
    modFilterOpt.on_change = [&] { modulesVm.setFilter(moduleFilter); };
    auto moduleFilterInput = Input(modFilterOpt);

    // CONTROLLER AMENDMENT A-1 (user-approved 2026-07-09): detailLines() does
    // libkmod disk I/O per call (facade moduleDetail + modprobeDetail,
    // app/src/modules_vm.cpp:225-231), and FTXUI re-renders on every event —
    // cache exactly like the devices detail pane above (tui_app.cpp:113-133).
    std::optional<std::string> modDetailForName;
    app::DetailDocument modDetailDoc;
    bool modDetailDirty = true;

    auto moduleDetail = Renderer([&] {
        const auto name = modulesVm.selectedModule();
        if (modDetailDirty || name != modDetailForName) {
            if (name != modDetailForName) moduleDetailScroll = 0;
            modDetailDoc = modulesVm.detailDocument();
            modDetailForName = name;
            modDetailDirty = false;
        }
        return views::renderDetailDocument(modDetailDoc,
                                           {.scrollOffset = moduleDetailScroll,
                                            .focused = detailFocused && activeTab == 1,
                                            .interiorWidth = detailInteriorWidth(1),
                                            .viewportHeight = detailViewportHeight(1)},
                                           theme);
    });
    auto modulesPane = Container::Vertical({moduleFilterInput, modulesMenu});
    auto modulesLayout = Container::Horizontal({modulesPane, moduleDetail});

    // No filter on the updates list (UpdatesVM exposes none) — mirrors modules
    // shape minus the filter input.
    Component updatesMenu;  // declared first for the B1 focus query, assigned below
    MenuOption updatesMenuOpt = MenuOption::Vertical();
    updatesMenuOpt.entries_option.transform = [&](const EntryState& s) {
        if (updatesVm.isHeader(s.index)) {
            return render::menuRow(render::formatChrome(s.label, theme), /*selected=*/false,
                                   updatesMenu->Focused() && !detailFocused, std::nullopt,
                                   Role::Muted, theme);
        }
        const int paneW = widePaneWidth();
        const std::string rawLabel =
            paneW < 66 ? updatesVm.compactRow(s.index, static_cast<std::size_t>(paneW)) : s.label;
        const auto state = updatesVm.stateForRow(s.index);
        const bool selected = s.active && state.has_value();
        return render::menuRow(render::formatChrome(rawLabel, theme), selected,
                               updatesMenu->Focused() && !detailFocused, std::nullopt,
                               roleForUpdateState(state), theme);
    };
    updatesMenu = Menu(&updatesVm.rowsRef(), &updatesVm.selectedRef(), updatesMenuOpt);

    std::optional<std::string> updDetailForId;
    app::DetailDocument updDetailDoc;
    bool updDetailDirty = true;

    auto updatesDetail = Renderer([&] {
        const auto cid = updatesVm.selectedCandidateId();
        if (updDetailDirty || cid != updDetailForId) {
            if (cid != updDetailForId) updatesDetailScroll = 0;
            updDetailDoc = updatesVm.detailDocument();
            updDetailForId = cid;
            updDetailDirty = false;
        }
        return views::renderDetailDocument(updDetailDoc,
                                           {.scrollOffset = updatesDetailScroll,
                                            .focused = detailFocused && activeTab == 2,
                                            .interiorWidth = detailInteriorWidth(2),
                                            .viewportHeight = detailViewportHeight(2)},
                                           theme);
    });
    auto updatesLayout = Container::Horizontal({updatesMenu, updatesDetail});

    // Snapshots tab (backup-rollback-engine, snapshot-ui spec). beta-06 task
    // 3.2 gives it the same filter interaction as Devices/Modules.
    std::string snapshotFilter;
    const std::string snapshotFilterPlaceholder =
        "filter snapshots" + std::string(theme.ellipsis());
    InputOption snapFilterOpt;
    snapFilterOpt.content = &snapshotFilter;
    snapFilterOpt.placeholder = snapshotFilterPlaceholder;
    snapFilterOpt.on_change = [&] { snapshotsVm.setFilter(snapshotFilter); };
    auto snapshotFilterInput = Input(snapFilterOpt);

    Component snapshotsMenu;  // declared first for the B1 focus query, assigned below
    MenuOption snapshotsMenuOpt = MenuOption::Vertical();
    snapshotsMenuOpt.entries_option.transform = [&](const EntryState& s) {
        // Colour by health, with HEAD/last-good taking the accent when healthy;
        // the health word (non-Ok rows) and the history-view chain markers are the
        // paired non-colour signals (§10). No health == the placeholder row, which
        // never takes the cursor (B3).
        const auto health = snapshotsVm.healthForRow(s.index);
        const bool selected = s.active && health.has_value();
        return render::menuRow(s.label, selected, snapshotsMenu->Focused() && !detailFocused,
                               std::nullopt,
                               roleForSnapshotRow(health, snapshotsVm.isHeadRow(s.index),
                                                  snapshotsVm.isLastGoodRow(s.index)),
                               theme);
    };
    snapshotsMenu = Menu(&snapshotsVm.rowsRef(), &snapshotsVm.selectedRef(), snapshotsMenuOpt);

    std::optional<std::string> snapDetailForId;
    app::DetailDocument snapDetailDoc;
    bool snapDetailDirty = true;

    // 'd' swaps the detail pane for the selected snapshot's diff against live
    // state. Not cached: diffLines() reads the VM's already-fetched result and
    // its content changes underneath us when the fetch lands.
    bool snapDiffView = false;
    std::string snapDiffForId;

    auto snapshotsDetail = Renderer([&] {
        if (snapDiffView) {
            Elements els;
            els.push_back(
                text("Changes: current state -> snapshot " + core::snapshotShortId(snapDiffForId)) |
                bold);
            els.push_back(render::hsep(theme));
            els.push_back(views::renderWrappedLines(
                snapshotsVm.diffLines(),
                {.scrollOffset = snapshotsDetailScroll, .interiorWidth = detailInteriorWidth(3)},
                theme));
            return vbox(std::move(els)) | flex;
        }
        const auto sid = snapshotsVm.selectedSnapshotId();
        if (snapDetailDirty || sid != snapDetailForId) {
            if (sid != snapDetailForId) snapshotsDetailScroll = 0;
            snapDetailDoc = snapshotsVm.detailDocument();
            snapDetailForId = sid;
            snapDetailDirty = false;
        }
        return views::renderDetailDocument(snapDetailDoc,
                                           {.scrollOffset = snapshotsDetailScroll,
                                            .focused = detailFocused && activeTab == 3,
                                            .interiorWidth = detailInteriorWidth(3),
                                            .viewportHeight = detailViewportHeight(3)},
                                           theme);
    });
    auto snapshotsPane = Container::Vertical({snapshotFilterInput, snapshotsMenu});
    auto snapshotsLayout = Container::Horizontal({snapshotsPane, snapshotsDetail});

    // Status/prompt row for the updates tab (DESIGN.md §3.2: one row, stable
    // edge). A modal still owns the row outright, but the install-progress text
    // (spec §5.5) and the shared status message now COMPOSE instead of one
    // shadowing the other: `UpdatesVM::onCompleted` clears the progress text only
    // for install task ids, so a guard refusal raised during an install
    // ("not installable from here…", Danger) used to be dropped from the row
    // entirely. Progress itself is neutral; composeStatus takes the max severity,
    // so the refusal keeps both its words and its colour (K2).
    auto updatesStatusRow = [&]() -> StatusRow {
        if (textPrompt) return {.text = textPrompt->prompt + textPrompt->buffer + "_"};
        if (confirm) return {.text = confirm->prompt};
        return composeStatus({{updatesVm.installProgressText(), app::StatusSeverity::Ok},
                              {statusVm.text(), statusVm.severity()}});
    };

    auto tabs = Container::Tab({layout, modulesLayout, updatesLayout, snapshotsLayout}, &activeTab);

    // B3: the cursor may only rest on a data row. Which rows those are comes
    // from the ViewModels — Devices name their headers directly, the other three
    // return no per-row state for their "(no …)" placeholder — so the frontend
    // re-derives nothing (§11).
    const nav::Selectable deviceSelectable = [&](int row) { return !listVm.isHeader(row); };
    const nav::Selectable moduleSelectable = [&](int row) {
        return modulesVm.signedForRow(row).has_value();
    };
    const nav::Selectable updateSelectable = [&](int row) {
        return updatesVm.stateForRow(row).has_value();
    };
    const nav::Selectable snapshotSelectable = [&](int row) {
        return snapshotsVm.healthForRow(row).has_value();
    };
    // Per-list memory of where the cursor was, so the snap can continue the
    // direction of travel instead of always falling downwards past a header.
    int lastDeviceRow = 0;
    int lastModuleRow = 0;
    int lastUpdateRow = 0;
    int lastSnapshotRow = 0;
    // Applied once per render pass for the active tab only. Render-time fix-up
    // is deliberate and mirrors FTXUI's own Menu::Clamp(): it is the single
    // point every path that can move the selection (arrow keys, a mouse click on
    // a header, a rebuild that changed the row layout) funnels through, and the
    // snap itself is pure and idempotent.
    auto snapSelection = [](int& selected, int& last, std::size_t rowCount,
                            const nav::Selectable& selectable) {
        const int dir = selected > last ? 1 : (selected < last ? -1 : 0);
        selected = nav::snapToSelectable(selected, static_cast<int>(rowCount), dir, selectable);
        last = selected;
    };

    // Each tab body is a pure per-view render function (tui/src/views/): the
    // shell hands it the active tab, the pre-rendered interactive components and
    // the resolved theme; the view composes tab bar, legend, master-detail split
    // and status line. Extracted with no behaviour change (DESIGN.md §9
    // navigation, §3.2 status edge).
    auto ui = Renderer(tabs, [&] {
        if (activeTab == 1) {
            snapSelection(modulesVm.selectedRef(), lastModuleRow, modulesVm.rowsRef().size(),
                          moduleSelectable);
        } else if (activeTab == 2) {
            snapSelection(updatesVm.selectedRef(), lastUpdateRow, updatesVm.rowsRef().size(),
                          updateSelectable);
        } else if (activeTab == 3) {
            snapSelection(snapshotsVm.selectedRef(), lastSnapshotRow, snapshotsVm.rowsRef().size(),
                          snapshotSelectable);
        } else {
            snapSelection(listVm.selectedRef(), lastDeviceRow, listVm.rowsRef().size(),
                          deviceSelectable);
        }
        // Minimum-size guard (DESIGN.md §3.2): below 80x24 the list/detail split
        // would overflow the screen, so show a concise message instead. 'q'
        // still quits (the CatchEvent wrapper is unaffected) and a resize
        // re-renders straight back into the full UI. The toggle boundary and the
        // notice are pure (views::), so K3 verifies both off-screen.
        const Dimensions term = Terminal::Size();
        if (views::belowMinimumSize(term.dimx, term.dimy)) {
            return views::renderMinSizeNotice();
        }
        if (activeTab == 1) {
            const StatusRow status = statusRow();
            return views::renderModulesView({.activeTab = activeTab,
                                             .banner = bannerText,
                                             .filterInput = moduleFilterInput->Render(),
                                             .columnHeader = modulesVm.columnHeader(),
                                             .list = modulesMenu->Render(),
                                             .detail = moduleDetail->Render(),
                                             .statusText = status.text,
                                             .leftPaneWidth = widePaneWidth(),
                                             .bannerRole = modulesBannerRole,
                                             .statusRole = status.role,
                                             .bannerGlyph = daemonBannerGlyph,
                                             .diagnosticLines = daemonDiagnostics,
                                             .showDiagnostics = showDiagnostics,
                                             .terminalWidth = term.dimx},
                                            theme);
        }
        if (activeTab == 2) {
            const StatusRow status = updatesStatusRow();
            const int paneW = widePaneWidth();
            const std::string headerLine =
                paneW < 66 ? updatesVm.compactColumnHeader(static_cast<std::size_t>(paneW))
                           : updatesVm.columnHeader();
            return views::renderUpdatesView({.activeTab = activeTab,
                                             .banner = bannerText,
                                             .requestBanner = updatesVm.requestBanner(),
                                             .columnHeader = headerLine,
                                             .list = updatesMenu->Render(),
                                             .detail = updatesDetail->Render(),
                                             .statusText = status.text,
                                             .leftPaneWidth = paneW,
                                             .statusRole = status.role,
                                             .bannerRole = updatesBannerRole,
                                             .bannerGlyph = updatesBannerGlyph,
                                             .diagnosticLines = updatesDiagnostics,
                                             .showDiagnostics = showDiagnostics,
                                             .terminalWidth = term.dimx},
                                            theme);
        }
        if (activeTab == 3) {
            // The preview modal replaces the master-detail body; build only the
            // interactive renders the active branch needs so a hidden Menu is
            // never rendered off-screen (behaviour-preserving vs. the prior
            // if/else that did the same).
            const StatusRow status = statusRow();
            views::SnapshotsView v{.activeTab = activeTab,
                                   .banner = bannerText,
                                   .statusText = status.text,
                                   .leftPaneWidth = widePaneWidth(),
                                   .statusRole = status.role,
                                   .bannerRole = snapshotsBannerRole,
                                   .bannerGlyph = snapshotsBannerGlyph,
                                   .diagnosticLines = snapshotsDiagnostics,
                                   .showDiagnostics = showDiagnostics,
                                   .terminalWidth = term.dimx};
            if (preview) {
                v.showPreview = true;
                v.previewLines = snapshotsVm.previewLines();
            } else {
                v.filterInput = snapshotFilterInput->Render();
                v.list = snapshotsMenu->Render();
                v.detail = snapshotsDetail->Render();
                v.guidanceLines = snapshotsVm.restoreGuidanceLines();
            }
            return views::renderSnapshotsView(std::move(v), theme);
        }
        // Legend is a full-width row like the other two tabs (it used to live
        // inside the 44-column left pane, where it truncated mid-shortcut). The
        // whole Devices tab composition now lives in views::renderDevicesView;
        // the shell supplies the interactive component renders and the theme.
        const StatusRow status = statusRow();
        return views::renderDevicesView(
            {.activeTab = activeTab,
             .filterInput = searchInput->Render(),
             .deviceList = deviceMenu->Render(),
             .detail = detailRenderer->Render(),
             .statusText = status.text,
             .leftPaneWidth = devicesPaneWidth(),
             .statusRole = status.role,
             .banner = daemonSentence,
             .bannerRole = daemonBannerRole,
             .bannerGlyph = daemonBannerGlyph,
             .diagnosticLines = daemonDiagnostics,
             .showDiagnostics = showDiagnostics,
             .terminalWidth = term.dimx,
             .viewLabel = std::string(core::displayDeviceView(listVm.view())),
             .countSummary = listVm.countSummary(),
             .kernelLogSupported = facade.capabilities().kernelLog},
            theme);
    });

    // Single tab-entry path shared by the 'm' cycle and the direct 1/2/3
    // keys, so the per-tab side effects (banner recompute, rebuild, updates
    // refresh) can never diverge between the two routes. Focus lands on the
    // tab's list: predictable, and it keeps single-key verbs live (the filter
    // guard below routes keys to a filter Input only while it owns focus).
    auto switchToTab = [&](int tab) {
        activeTab = tab;
        detailFocused = false;
        // Every tab the daemon feeds shows the same note, so it is recomputed on
        // every entry rather than per-tab — a user who never opens Snapshots
        // still learns the daemon is down.
        refreshDaemonNote();
        if (tab == 1) {
            // Text and valence together (design D6) — nothing downstream reads
            // the string to decide the colour.
            const auto line = modulesVm.bannerLine();
            bannerText = line.text;
            modulesBannerRole = roleForSeverity(line.severity);
            modulesVm.rebuild();
            modDetailDirty = true;       // A-1: fresh snapshot under the cache
            modulesVm.fillSignatures();  // cached names are skipped
            modulesMenu->TakeFocus();
        } else if (tab == 2) {
            refreshUpdatesBanner();
            updatesVm.rebuild();
            updDetailDirty = true;  // A-1 idiom: fresh snapshot under the cache
            prunePending();
            pending.push_back(facade.refreshUpdates());  // fresh data on entry
            updatesMenu->TakeFocus();
        } else if (tab == 3) {
            snapshotsVm.rebuild();
            refreshDaemonNote();  // after rebuild: the refresh it triggered may have changed it
            bannerText = snapshotsVm.banner();  // after rebuild: banner reads the rebuilt metas
            snapDetailDirty = true;             // A-1 idiom: fresh snapshot under the cache
            prunePending();
            pending.push_back(facade.refreshSnapshots());  // fresh data on entry
            snapshotsMenu->TakeFocus();
        } else {
            deviceMenu->TakeFocus();
        }
    };

    auto root = CatchEvent(ui, [&](const Event& event) {
        if (event == Event::Custom) {
            detailDirty = true;
            modDetailDirty = true;   // A-1: drained posts may rebuild the modules model
            updDetailDirty = true;   // A-1 idiom: drained posts may rebuild the updates model
            snapDetailDirty = true;  // A-1 idiom: drained posts may rebuild the snapshots model
            dispatcher.drain();
            // Review finding I-1: banner() queries the PAL (systemInfo()) and must
            // never run in Render() (DESIGN.md §8) — recompute it here, the same
            // drain point that just applied a queued rebuild()/refresh completion,
            // so availability/version/"reboot required" don't go stale between tab
            // entries. Gated to the active tab only — same reasoning as the other
            // two A-1 dirty flags above.
            if (activeTab == 2) refreshUpdatesBanner();
            if (activeTab == 3) bannerText = snapshotsVm.banner();
            // The daemon note is NOT tab-gated here, unlike the two above: it is
            // the same note on every tab the daemon feeds, and this drain is
            // where a completed refresh first reveals that the helper is not
            // answering. Without it the note only existed from the next tab
            // ENTRY onward, so the Devices tab a user starts on stayed silent
            // while its verbs sat dimmed. Reads BackendStatusVM state only — no
            // PAL query, so it is safe at drain frequency (unlike banner()).
            refreshDaemonNote();
            return true;
        }
        if (textPrompt) {  // modal typed input
            if (event == Event::Return) {
                auto submit = std::move(textPrompt->onSubmit);
                const std::string value = textPrompt->buffer;
                textPrompt.reset();
                if (!value.empty()) submit(value);
            } else if (event == Event::Escape) {
                textPrompt.reset();
            } else if (event == Event::Backspace && !textPrompt->buffer.empty()) {
                textPrompt->buffer.pop_back();
            } else if (event.is_character()) {
                const char c = event.character()[0];
                if ((std::isalnum(static_cast<unsigned char>(c)) != 0) || c == '_' || c == '-')
                    textPrompt->buffer += c;
            }
            return true;
        }
        if (confirm) {  // modal y/n — swallow everything else
            if (event == Event::Character('y')) {
                auto go = std::move(confirm->onYes);
                confirm.reset();
                go();
            } else if (event == Event::Character('n') || event == Event::Escape) {
                confirm.reset();
            }
            return true;
        }
        if (preview) {  // restore preview modal — explicit confirm only
            if (event == Event::Character('y')) {
                auto go = std::move(preview->onConfirm);
                preview.reset();
                go();
            } else if (event == Event::Character('n') || event == Event::Escape) {
                preview.reset();  // dismissed without restoring
            }
            return true;  // swallow everything else while open (DESIGN.md §8)
        }
        const Component filterInput = activeTab == 0   ? searchInput
                                      : activeTab == 1 ? moduleFilterInput
                                      : activeTab == 3 ? snapshotFilterInput
                                                       : nullptr;
        const Component activeMenu = activeTab == 0   ? deviceMenu
                                     : activeTab == 1 ? modulesMenu
                                     : activeTab == 2 ? updatesMenu
                                                      : snapshotsMenu;
        const nav::PaneFocus currentFocus =
            (filterInput && filterInput->Focused())
                ? nav::PaneFocus::Filter
                : (detailFocused ? nav::PaneFocus::Detail : nav::PaneFocus::List);

        auto scrollActiveDetail = [&](int delta, bool toStart, bool toEnd) {
            int& scroll = activeTab == 0   ? deviceDetailScroll
                          : activeTab == 1 ? moduleDetailScroll
                          : activeTab == 2 ? updatesDetailScroll
                                           : snapshotsDetailScroll;
            const app::DetailDocument& doc = activeTab == 0   ? detailDoc
                                             : activeTab == 1 ? modDetailDoc
                                             : activeTab == 2 ? updDetailDoc
                                                              : snapDetailDoc;
            const int total =
                (activeTab == 0 && deviceLogView)
                    ? static_cast<int>(deviceLogVm.displayLines().size())
                    : static_cast<int>(
                          views::layoutDetailDocument(doc, detailInteriorWidth(activeTab)).size());
            const int viewH = std::max(1, detailViewportHeight(activeTab) - 1);
            if (toStart) {
                scroll = 0;
            } else if (toEnd) {
                scroll = views::clampDetailScroll(total, total, viewH);
            } else {
                scroll = views::clampDetailScroll(scroll + delta, total, viewH);
            }
        };

        switch (nav::routeFocusKey(/*modalOpen=*/false, currentFocus, event)) {
            case nav::FocusKeyAction::ModalHandled:
                return true;
            case nav::FocusKeyAction::FilterToList:
                detailFocused = false;
                activeMenu->TakeFocus();
                return true;
            case nav::FocusKeyAction::ClearFilterToList:
                if (activeTab == 0) {
                    filter.clear();
                    listVm.setFilter(filter);
                } else if (activeTab == 1) {
                    moduleFilter.clear();
                    modulesVm.setFilter(moduleFilter);
                } else {
                    snapshotFilter.clear();
                    snapshotsVm.setFilter(snapshotFilter);
                }
                detailFocused = false;
                activeMenu->TakeFocus();
                return true;
            case nav::FocusKeyAction::PassToFilter:
                return false;  // characters, backspace, arrows, mouse → the Input
            case nav::FocusKeyAction::FocusDetail:
                detailFocused = true;
                return true;
            case nav::FocusKeyAction::FocusList:
                detailFocused = false;
                activeMenu->TakeFocus();
                return true;
            case nav::FocusKeyAction::DetailScrollUp:
                scrollActiveDetail(-1, false, false);
                return true;
            case nav::FocusKeyAction::DetailScrollDown:
                scrollActiveDetail(1, false, false);
                return true;
            case nav::FocusKeyAction::DetailPageUp:
                scrollActiveDetail(-std::max(1, detailViewportHeight(activeTab) - 2), false, false);
                return true;
            case nav::FocusKeyAction::DetailPageDown:
                scrollActiveDetail(std::max(1, detailViewportHeight(activeTab) - 2), false, false);
                return true;
            case nav::FocusKeyAction::DetailScrollHome:
                scrollActiveDetail(0, true, false);
                return true;
            case nav::FocusKeyAction::DetailScrollEnd:
                scrollActiveDetail(0, false, true);
                return true;
            case nav::FocusKeyAction::SwallowInDetail:
                return true;
            case nav::FocusKeyAction::DispatchCommand:
                break;
        }
        if (event == Event::Character('[')) {
            leftPaneDelta -= 4;
            return true;
        }
        if (event == Event::Character(']')) {
            leftPaneDelta += 4;
            return true;
        }
        if (event == Event::Character('=')) {
            leftPaneDelta = 0;
            return true;
        }
        if (event == Event::Character('/') &&
            (activeTab == 0 || activeTab == 1 || activeTab == 3)) {  // updates has no filter
            detailFocused = false;
            (activeTab == 0   ? searchInput
             : activeTab == 1 ? moduleFilterInput
                              : snapshotFilterInput)
                ->TakeFocus();
            return true;
        }
        // Diagnostics reveal (design D4). Global like 'm' and the digits; 'd' was
        // the natural mnemonic but is already bound per-view. It acts only while
        // a backend is actually degraded — otherwise the key is inert and the
        // legend never advertises it, so it can never open an empty region.
        if (event == Event::Character('i') &&
            !(updatesDiagnostics.empty() && daemonDiagnostics.empty() &&
              snapshotsDiagnostics.empty())) {
            showDiagnostics = !showDiagnostics;
            return true;
        }
        if (event == Event::Escape && showDiagnostics) {
            showDiagnostics = false;  // closes the reveal instead of quitting
            return true;
        }
        if (event == Event::Escape && activeTab == 0 && deviceLogView) {
            deviceLogView = false;
            deviceDetailScroll = 0;
            detailDirty = true;
            return true;
        }
        if (event == Event::Character('m')) {
            switchToTab((activeTab + 1) % 4);  // Devices → Modules → Updates → Snapshots → …
            return true;
        }
        if (event == Event::Character('1')) {
            switchToTab(0);
            return true;
        }
        if (event == Event::Character('2')) {
            switchToTab(1);
            return true;
        }
        if (event == Event::Character('3')) {
            switchToTab(2);
            return true;
        }
        if (event == Event::Character('4')) {
            switchToTab(3);
            return true;
        }
        if (event == Event::Character('q') || event == Event::Escape) {
            if (facade.installActive()) {
                confirm =
                    PendingConfirm{.onYes = [&] { screen.Exit(); },
                                   .prompt =
                                       "firmware flash continues in the fwupd daemon; closing does "
                                       "NOT cancel it. quit? (y/n)"};
                return true;
            }
            screen.Exit();
            return true;
        }
        if (activeTab == 1) {  // ----- modules keys -----
            if (event == Event::Character('l')) {
                if (refusedByDaemon()) return true;
                textPrompt = PendingText{.onSubmit =
                                             [&](const std::string& name) {
                                                 prunePending();
                                                 pending.push_back(facade.loadModule(name));
                                             },
                                         .prompt = "load module: ",
                                         .buffer = ""};
                return true;
            }
            if (event == Event::Character('u')) {
                const auto name = modulesVm.selectedModule();
                if (!name) return true;
                const auto verdict = facade.canUnloadModule(*name);
                if (!verdict.allowed) {
                    bus.publish(core::TaskCompletedEvent{
                        .taskId = "guard",
                        .ok = false,
                        .message = "cannot unload " + *name + ": " + verdict.reason});
                    return true;
                }
                if (refusedByDaemon()) return true;
                confirm = PendingConfirm{.onYes =
                                             [&, name = *name] {
                                                 prunePending();
                                                 pending.push_back(facade.unloadModule(name));
                                             },
                                         .prompt = "unload module " + *name + "? (y/n)"};
                return true;
            }
            return false;  // filter input / menu / mouse
        }
        if (activeTab == 2) {  // ----- updates keys -----
            if (event == Event::Character('u')) {
                const auto args = updatesVm.selectedInstall();
                if (!args) {
                    bus.publish(core::TaskCompletedEvent{
                        .taskId = "guard",
                        .ok = false,
                        .message = updatesVm.installInProgress()
                                       ? "firmware installation already in progress — do not "
                                         "disconnect"
                                       : "not installable from here (status-only or external "
                                         "download — run `fwupdmgr update`)"});
                    return true;
                }
                confirm = PendingConfirm{.onYes =
                                             [&, a = *args] {
                                                 prunePending();
                                                 pending.push_back(facade.installUpdate(
                                                     a.providerId, a.candidateId, a.release));
                                             },
                                         .prompt = args->confirmText + " (y/n)"};
                return true;
            }
            if (event == Event::Character('r')) {
                prunePending();
                pending.push_back(facade.refreshUpdates());
                return true;
            }
            if (event == Event::Character('d')) {
                updatesVm.dismissRequest();
                return true;
            }
            return false;  // filter input / menu / mouse
        }
        if (activeTab == 3) {                      // ----- snapshots keys -----
            if (event == Event::Character('s')) {  // create manual snapshot (label prompt)
                if (refusedByDaemon()) return true;
                textPrompt = PendingText{.onSubmit =
                                             [&](const std::string& label) {
                                                 prunePending();
                                                 pending.push_back(facade.createSnapshot(label));
                                             },
                                         .prompt = "snapshot label: ",
                                         .buffer = ""};
                return true;
            }
            if (event == Event::Character('r')) {  // restore selected (preview modal)
                const auto args = snapshotsVm.selectedRestore();
                if (!args) {
                    // Refused locally: placeholder row or corrupt/unsupported
                    // snapshot (DESIGN.md §5.3: the key stays documented, the
                    // status line explains the refusal).
                    bus.publish(core::TaskCompletedEvent{
                        .taskId = "guard",
                        .ok = false,
                        .message = "cannot restore: no healthy snapshot selected"});
                    return true;
                }
                // The preview fetch below is itself an IPC read of the daemon's
                // store, so the modal must not open either.
                if (refusedByDaemon()) return true;
                // Preview first, restore only on explicit confirm from it
                // (snapshot-ui spec). The diff fetch is async — the modal opens
                // immediately in its loading state and fills in when it lands.
                snapshotsVm.requestPreview(args->id);
                preview = PendingPreview{.onConfirm = [&, a = *args] {
                    prunePending();
                    pending.push_back(facade.restoreSnapshot(a.id));
                }};
                return true;
            }
            if (event == Event::Character('d')) {  // toggle diff against live state
                if (snapDiffView) {
                    snapDiffView = false;
                    snapDetailDirty = true;
                    return true;
                }
                const auto id = snapshotsVm.selectedSnapshotId();
                if (!id) {
                    bus.publish(
                        core::TaskCompletedEvent{.taskId = "guard",
                                                 .ok = false,
                                                 .message = "cannot diff: no snapshot selected"});
                    return true;
                }
                if (refusedByDaemon()) return true;  // the diff is the daemon's read too
                snapshotsVm.requestPreview(*id);
                // Remember which snapshot this diff describes: the selection
                // can move while the pane is open, and a diff silently
                // re-labelled to the newly selected row would be a lie.
                snapDiffForId = *id;
                snapDiffView = true;
                return true;
            }
            if (event == Event::Character('h')) {  // toggle parent-chain history
                snapshotsVm.setHistoryView(!snapshotsVm.historyView());
                snapDetailDirty = true;
                return true;
            }
            if (event == Event::Character('x')) {  // delete selected (confirm modal)
                const auto args = snapshotsVm.selectedDelete();
                if (!args) {
                    bus.publish(core::TaskCompletedEvent{
                        .taskId = "guard",
                        .ok = false,
                        .message = "cannot delete: no deletable snapshot selected"});
                    return true;
                }
                if (refusedByDaemon()) return true;
                confirm = PendingConfirm{.onYes =
                                             [&, a = *args] {
                                                 prunePending();
                                                 pending.push_back(facade.deleteSnapshot(a.id));
                                             },
                                         .prompt = args->confirmText + " (y/n)"};
                return true;
            }
            return false;  // menu / mouse
        }
        // ----- devices keys (activeTab == 0) -----
        if (nav::shouldToggleDeviceView(activeTab, deviceMenu->Focused() && !detailFocused,
                                        event)) {
            listVm.toggleView();
            detailDirty = true;
            return true;
        }
        if (event == Event::Character('e')) {  // list focused — the filter guard above ran
            const auto id = listVm.selectedDeviceId();
            if (!id) return true;
            const auto device = facade.findById(*id);
            if (!device) return true;
            const bool enable = device->status == core::DeviceStatus::Disabled;
            if (!enable) {
                const auto verdict = facade.canDisable(*id);
                if (!verdict.allowed) {
                    // Surface the advisory refusal with the affected device name so it
                    // stays unambiguous even if the user moves selection afterward.
                    bus.publish(core::TaskCompletedEvent{
                        .taskId = "guard",
                        .ok = false,
                        .message = "cannot disable " + core::displayDeviceName(*device) + ": " +
                                   verdict.reason});
                    return true;
                }
            }
            if (refusedByDaemon()) return true;
            confirm = PendingConfirm{
                .onYes =
                    [&, id = *id, enable] {
                        prunePending();
                        pending.push_back(facade.setDeviceEnabled(id, enable));
                    },
                .prompt = std::string(enable ? "enable " : "disable ") + device->name + "? (y/n)"};
            return true;
        }
        if (event == Event::Character('U')) {  // surgical unbind (advanced)
            const auto id = listVm.selectedDeviceId();
            const auto device = id ? facade.findById(*id) : std::nullopt;
            if (!device) return true;
            const auto verdict = facade.canDisable(*id);
            if (!verdict.allowed) {
                bus.publish(core::TaskCompletedEvent{.taskId = "guard",
                                                     .ok = false,
                                                     .message = "cannot unbind " +
                                                                core::displayDeviceName(*device) +
                                                                ": " + verdict.reason});
                return true;
            }
            if (refusedByDaemon()) return true;
            confirm = PendingConfirm{.onYes =
                                         [&, id = *id] {
                                             prunePending();
                                             pending.push_back(facade.unbindDriver(id));
                                         },
                                     .prompt = "unbind driver from " + device->name +
                                               "? (advanced, not persistent) (y/n)"};
            return true;
        }
        if (event == Event::Character('B')) {  // surgical bind (advanced)
            if (refusedByDaemon()) return true;
            const auto id = listVm.selectedDeviceId();
            const auto device = id ? facade.findById(*id) : std::nullopt;
            if (!device) return true;
            std::string prefill = device->boundDriver.value_or("");
            if (prefill.empty()) {
                const auto candidates = facade.driverInfo(*id);
                if (!candidates.empty()) prefill = candidates.front().name;
            }
            textPrompt = PendingText{.onSubmit =
                                         [&, id = *id](const std::string& driver) {
                                             prunePending();
                                             pending.push_back(facade.bindDriver(id, driver));
                                         },
                                     .prompt = "bind driver to " + device->name + ": ",
                                     .buffer = prefill};
            return true;
        }
        if (event == Event::Character('L') && facade.capabilities().kernelLog) {
            if (deviceLogView) {
                deviceLogView = false;
                deviceDetailScroll = 0;
                detailDirty = true;
                return true;
            }
            const auto id = listVm.selectedDeviceId();
            if (!id) {
                bus.publish(core::TaskCompletedEvent{
                    .taskId = "guard",
                    .ok = false,
                    .message = "cannot open kernel log: no device selected"});
                return true;
            }
            deviceLogView = true;
            deviceLogForId = *id;
            deviceDetailScroll = 0;
            deviceLogVm.loadOrRefresh(*id);
            return true;
        }
        if (event == Event::Character('r')) {
            if (deviceLogView && facade.capabilities().kernelLog) {
                if (const auto id = listVm.selectedDeviceId()) {
                    deviceLogForId = *id;
                    deviceLogVm.loadOrRefresh(*id);
                }
                return true;
            }
            // Drop already-completed refreshes so `pending` stays bounded over
            // a long session instead of growing by one future per keypress.
            prunePending();
            pending.push_back(facade.refresh());  // fire; results arrive via the dispatcher
            return true;
        }
        return false;  // let Input / Menu handle the rest (incl. mouse)
    });

    // The list, not the filter, owns focus at startup so single-key verbs work
    // immediately; '/' reaches the filter.
    deviceMenu->TakeFocus();

    // Initial populate synchronously so the first frame is not empty and so the
    // status line stays silent for the initial enumeration (statusVm is armed
    // only afterward). Events published by refresh() are drained onto this (UI)
    // thread before the loop starts.
    //
    // The try spans from here (not just screen.Loop()) because hotplug/delayed
    // own live threads: the DelayedScheduler timer thread exists as soon as
    // `delayed` is constructed, and hotplug.start() launches the udev reader
    // thread mid-block. An exception escaping any of these pre-loop calls
    // (drain(), start(), a publish()) must therefore ALSO stop those threads
    // before the ViewModels/dispatcher/screen unwind — the same use-after-
    // destruction Deviation 2 exists to prevent. Widening the try makes that
    // safety structural rather than resting on the (currently true, but fragile
    // and cross-file) invariant that nothing schedules onto delayed or publishes
    // into a VM before the loop begins.
    try {
        facade.refresh().wait();
        dispatcher.drain();
        // Startup lands on Devices WITHOUT going through switchToTab, and this
        // initial refresh is where an unreachable helper is first discovered —
        // so the note has to be computed here, after it. Without this the first
        // screen a user sees claimed nothing was wrong while every mutating
        // verb sat dimmed, and the note only appeared once they happened to
        // visit another tab and come back. The GUI shows it from its first
        // frame; this is what keeps the two surfaces saying the same thing at
        // the same time.
        refreshDaemonNote();
        statusVm.arm();
        if (auto started = hotplug.start(); !started) {
            // Degrade gracefully: without live events, 'r' refresh still works.
            bus.publish(core::ErrorEvent{.source = "hotplug", .message = started.error().message});
        }
        if (selfTest) {
            // Same line as the GUI's --self-test: wiring + one enumeration
            // proved, without ever entering the alternate screen.
            std::cout << "self-test rows: " << listVm.rowsRef().size() << "\n";
        } else {
            screen.Loop(root);
        }
    } catch (...) {
        // Exception-safe teardown (deviation from the brief, user-approved — see
        // .superpowers/sdd/task-8-notes.md Deviation 2). Without this, plain
        // reverse-declaration-order unwind would destroy statusVm/detailVm/
        // listVm/dispatcher/screen while the udev reader thread (monitor, owned by
        // hotplug) and the DelayedScheduler timer thread (delayed) are still live
        // — both call back into bus.publish() -> VM handlers -> dispatcher.post()
        // -> screen, a genuine use-after-destruction. hotplug/delayed are declared
        // before screen/dispatcher/the VMs, so they are guaranteed still alive here
        // on every exit path. try/catch (rather than a function-scope RAII guard)
        // keeps these calls and the normal-path calls below mutually exclusive, so
        // stop()/shutdown() run exactly once per exit path, and keeps them firing
        // before the function unwinds its locals — preserving the brief's documented
        // normal-path sequence (stop event sources -> drain pending refreshes ->
        // return) instead of reordering it the way a plain scope guard destroyed at
        // function-return time would. stop()/shutdown() are each idempotent regardless.
        hotplug.stop();
        delayed.shutdown();
        // Mirror the normal-path drain below: an enumeration still running on the
        // scheduler when the exception was thrown could otherwise publish into
        // listVm/detailVm/statusVm while they are being destroyed during stack
        // unwind. Wait for every submitted refresh to finish before rethrowing.
        drainPending(pending);
        throw;
    }

    // Stop event sources before the VMs/dispatcher unwind: monitor reader thread
    // (no new events into the debounce map), then the timer thread (no flush/clear
    // callback can still publish into a VM being torn down).
    hotplug.stop();
    delayed.shutdown();

    // Teardown safety: the VMs' EventBus handlers capture `this`. An enumeration still
    // running on the scheduler would publish into a half-destroyed VM as these locals
    // unwind (the scheduler is destroyed AFTER the VMs in stack order, so its drain/join
    // happens too late). Wait for every submitted refresh to finish here — by the time a
    // refresh's future is ready, its synchronous publish→onModelChanged→dispatcher.post
    // chain has completed while the VMs are still alive. This also honors
    // ApplicationFacade::refresh()'s documented lifetime contract (the future MUST be
    // awaited before the facade is destroyed).
    drainPending(pending);
    return 0;
}
// NOLINTEND(readability-function-cognitive-complexity,readability-function-size)

}  // namespace devmgr::tui
