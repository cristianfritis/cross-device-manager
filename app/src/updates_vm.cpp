#include "devmgr/app/updates_vm.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "devmgr/core/backend_wording.hpp"
#include "devmgr/core/terminal_width.hpp"

namespace devmgr::app {
namespace {

constexpr std::string_view kInstallTaskPrefix = "install-update:";
// "Checked every provider, nothing to install" — a whole-view claim, so it is
// gated on every provider having actually reported (design D5).
constexpr const char* kPlaceholderRow = "(no updates available)";
// The pre-first-report row: §6 "Initial loading — show what is being loaded",
// §6.1 "the first frame is never empty". Distinct from kPlaceholderRow because
// "not checked yet" is not "nothing found".
constexpr const char* kLoadingRow = "(checking for updates)";
constexpr const char* kRemoteOnlyGuidance = "external download required — run `fwupdmgr update`";

constexpr std::size_t kUpdateProviderCols = 6;
constexpr std::size_t kUpdateNameCols = 20;
constexpr std::size_t kUpdateVersionCols = 20;
constexpr std::size_t kUpdateDetailLabelWidth = 14;

// Fixed-column update row using terminal display-cell widths so status text
// (up to date / external / reboot / available / installed) never truncates
// at 120 columns while keeping multi-byte UTF-8 aligned.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::string formatRow(const std::string& provider, const std::string& name,
                      const std::string& version, const std::string& status) {
    return core::padToWidth(provider, kUpdateProviderCols, "") + " " +
           core::padToWidth(name, kUpdateNameCols, "") + " " +
           core::padToWidth(version, kUpdateVersionCols, "") + " " + status;
}

bool hasLocalRelease(const core::UpdateCandidate& c) {
    return std::ranges::any_of(c.releases, &core::ReleaseInfo::localCab);
}

bool remoteOnly(const core::UpdateCandidate& c) {
    return !c.releases.empty() && !hasLocalRelease(c);
}

bool hasStaleMetadata(const core::UpdateProviderState& s) {
    for (const auto& notice : s.availability.notices) {
        std::string lower = notice;
        std::ranges::transform(lower, lower.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        if (lower.find("days old") != std::string::npos ||
            lower.find("stale") != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string versionCellFor(const core::UpdateCandidate& c) {
    if (c.candidateVersion && !c.candidateVersion->empty()) {
        return c.currentVersion + " -> " + *c.candidateVersion;
    }
    return c.currentVersion.empty() ? "-" : c.currentVersion;
}

std::string statusCellFor(const core::UpdateCandidate& c, const core::UpdateProviderState& state,
                          const std::vector<core::PendingAction>& pending,
                          const std::string& installingId, bool detailed = false) {
    if (!installingId.empty() && c.id == installingId) {
        return "installing — do not disconnect";
    }
    const bool rebootPending = std::ranges::any_of(pending, [&](const core::PendingAction& p) {
        return p.providerId == state.providerId && p.deviceId == c.id &&
               p.disposition == core::InstallDisposition::NeedsReboot;
    });
    if (rebootPending) return "reboot required";
    if (c.candidateVersion && !c.candidateVersion->empty()) {
        if (remoteOnly(c)) return "external download";
        return "available";
    }
    if (state.providerId == "dkms") return "installed";
    if (hasStaleMetadata(state)) {
        return detailed ? "no known update in local catalog (metadata stale)"
                        : "no known update (stale catalog)";
    }
    return "up to date";
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
DetailRow makeUpdateKvRow(std::string label, std::string value, bool monospace = false) {
    std::string copy = value;
    return DetailRow{.label = std::move(label),
                     .value = std::move(value),
                     .kind = DetailRowKind::KeyValue,
                     .monospace = monospace,
                     .copyValue = std::move(copy)};
}

// Marker precedence: "reboot required" (durable pending state for THIS device,
// M1 — never derived from the candidate itself, V4) > "external download"
// (remote-only releases ⇒ verb disabled, V1) > "".
std::string markerFor(const core::UpdateCandidate& c, const std::string& providerId,
                      const std::vector<core::PendingAction>& pending) {
    const bool rebootPending = std::ranges::any_of(pending, [&](const core::PendingAction& p) {
        return p.providerId == providerId && p.deviceId == c.id &&
               p.disposition == core::InstallDisposition::NeedsReboot;
    });
    if (rebootPending) return "reboot required";
    if (remoteOnly(c)) return "external download";
    return "";
}

// Confirm-modal text (spec §9): version delta + needs-reboot warn + duration.
std::string confirmTextFor(const core::UpdateCandidate& c, const core::ReleaseInfo& release) {
    std::string t = "Install " + c.displayName + ": " + c.currentVersion + " → " + release.version;
    if (c.facts.needsRebootAfterUpdate) t += " — reboot required after install";
    if (release.installDurationSec) t += " (~" + std::to_string(*release.installDurationSec) + "s)";
    return t;
}

// Secure Boot line — ModulesVM's exact wording (Phase 5 reuse per spec §8.3).
std::string secureBootLine(const std::optional<pal::ISystemInfo::Info>& info) {
    if (!info) return "Secure Boot: unknown";
    // A state the platform could not read reads as "unknown", never as "off":
    // "off" is a claim that unsigned modules WILL load.
    const char* state = !info->secureBoot ? "unknown" : (*info->secureBoot ? "ON" : "off");
    std::string b = std::string("Secure Boot: ") + state + " · Lockdown: " + info->lockdownMode;
    if (info->secureBoot.value_or(false) || info->lockdownMode != "none")
        b += " — unsigned modules will be rejected";
    return b;
}

// The banner segment for one provider.
//
// Available: "<providerId> <version>" — the provider's own name is the useful
// key when it IS serving. Degraded: the shared sentence alone, with no provider
// prefix and no error message. It already names the backend in the user's
// language, and the raw detail lives in the note's diagnostic — the concatenation
// this replaces is what put org.freedesktop.DBus.Error.ServiceUnknown on screen.
std::string availabilitySegment(const core::UpdateProviderState& s) {
    if (s.availability.available)
        return s.providerId + " " + s.availability.version.value_or("available");
    const auto backend = core::backendForProvider(s.providerId);
    if (!backend) return s.providerId + " unavailable";  // no sentence to offer; invent none
    const auto code = s.availability.error ? s.availability.error->code : core::Error::Code::Io;
    return core::unavailabilityText(*backend, core::kindFor(code));
}

// D5: the empty-result string is a whole-view claim, so one provider that could
// not be checked withdraws it for the whole view.
bool allProvidersAvailable(const std::vector<core::UpdateProviderState>& snapshot) {
    return std::ranges::all_of(
        snapshot, [](const core::UpdateProviderState& s) { return s.availability.available; });
}

DetailSection buildReleaseSection(const core::UpdateCandidate& c) {
    DetailSection section{.title = "Releases", .rows = {}};
    for (const auto& r : c.releases) {
        std::string val = r.localCab ? "[local]" : "[remote]";
        if (!r.summary.empty()) val += " — " + r.summary;
        section.rows.push_back(DetailRow{.label = "Release " + r.version,
                                         .value = std::move(val),
                                         .kind = DetailRowKind::ListItem,
                                         .monospace = false,
                                         .copyValue = r.version});
    }
    if (remoteOnly(c)) {
        section.rows.push_back(DetailRow{.label = "",
                                         .value = kRemoteOnlyGuidance,
                                         .kind = DetailRowKind::Prose,
                                         .monospace = false,
                                         .copyValue = std::nullopt});
    }
    return section;
}

// Restores the highlighted candidate by (providerId, id) after a rebuild, then
// falls back to the first real candidate row rather than a section header.
int restoreSelection(const std::vector<std::optional<std::pair<std::size_t, std::size_t>>>& refs,
                     const std::vector<core::UpdateProviderState>& snapshot,
                     const std::optional<std::pair<std::string, std::string>>& keep, int current,
                     int rowCount) {
    if (keep) {
        for (std::size_t i = 0; i < refs.size(); ++i) {
            const auto& ref = refs[i];
            if (!ref) continue;
            const auto& state = snapshot[ref->first];
            if (state.providerId == keep->first &&
                state.candidates[ref->second].id == keep->second) {
                return static_cast<int>(i);
            }
        }
    }
    const int clamped = std::clamp(current, 0, rowCount - 1);
    if (refs[static_cast<std::size_t>(clamped)].has_value()) return clamped;
    for (std::size_t i = 0; i < refs.size(); ++i) {
        if (refs[i].has_value()) return static_cast<int>(i);
    }
    return clamped;
}

}  // namespace

UpdatesVM::UpdatesVM(ApplicationFacade& facade, runtime::EventBus& bus, IUiDispatcher& dispatcher)
    : facade_(facade), bus_(bus), dispatcher_(dispatcher), backendStatus_(facade.backendStatus()) {
    subRefreshed_ = bus_.subscribe<core::UpdatesRefreshedEvent>(
        [this](const core::UpdatesRefreshedEvent&) { queueRebuild(); });
    subChanged_ = bus_.subscribe<core::UpdatesChangedEvent>(
        [this](const core::UpdatesChangedEvent&) { queueRefresh(); });
    subRequest_ = bus_.subscribe<core::UpdateRequestEvent>(
        [this](const core::UpdateRequestEvent& e) { onRequest(e); });
    subProgress_ = bus_.subscribe<core::TaskProgressEvent>(
        [this](const core::TaskProgressEvent& e) { onProgress(e); });
    subCompleted_ = bus_.subscribe<core::TaskCompletedEvent>(
        [this](const core::TaskCompletedEvent& e) { onCompleted(e); });
}

UpdatesVM::~UpdatesVM() {
    // Clear the alive token FIRST (ModulesVM i-2 contract): closures already
    // sitting in a queuing dispatcher (FTXUI/Qt, T11/T12) check it and no-op
    // instead of touching a dead VM. Safe without a mutex: the destructor and
    // IUiDispatcher::post()'s execution both happen on the UI thread.
    alive_->store(false);
    // Future custody (ApplicationFacade::refreshUpdates contract): the worker
    // captures the facade, so the last outstanding handle must be waited
    // before the composition root tears the facade down — that wait is here.
    if (lastRefresh_.valid()) lastRefresh_.wait();
}

void UpdatesVM::queueRebuild() {
    if (rebuildQueued_.exchange(true)) return;  // coalesce bursts
    auto alive = alive_;
    dispatcher_.post([this, alive] {
        if (!alive->load()) return;  // VM died before this ran
        rebuildQueued_.store(false);
        rebuild();
    });
}

void UpdatesVM::queueRefresh() {
    if (refreshQueued_.exchange(true)) return;  // coalesce provider-signal bursts
    auto alive = alive_;
    dispatcher_.post([this, alive] {
        if (!alive->load()) return;  // VM died before this ran
        refreshQueued_.store(false);
        // Custody: wait out the previous worker before dropping its handle —
        // coalescing bounds this to at most one in flight, and the read-side
        // enumerate pass is short, so the UI-thread wait is bounded.
        if (lastRefresh_.valid()) lastRefresh_.wait();
        lastRefresh_ = facade_.refreshUpdates();
    });
}

void UpdatesVM::postWake() {
    // Empty post: its only job is to wake the UI loop so banners/progress
    // strings (read every frame) repaint. No VM state touched — no token needed.
    dispatcher_.post([] {});
}

void UpdatesVM::onRequest(const core::UpdateRequestEvent& e) {
    {
        std::scoped_lock lock(textMutex_);
        if (e.kind == "post") {
            requestBanner_ = "After flash (" + e.deviceId + "): " + e.message;
        } else {
            requestBanner_ = "Device request (" + e.kind + ") " + e.deviceId + ": " + e.message;
        }
    }
    postWake();
}

void UpdatesVM::onProgress(const core::TaskProgressEvent& e) {
    if (!e.taskId.starts_with(kInstallTaskPrefix)) return;
    const std::string cid = e.taskId.substr(kInstallTaskPrefix.size());
    std::string text = "installing " + cid + ": ";
    if (e.percent >= 0) text += std::to_string(e.percent) + "% ";
    bool idChanged = false;
    {
        std::scoped_lock lock(textMutex_);
        if (installingCandidateId_ != cid) {
            installingCandidateId_ = cid;
            idChanged = true;
        }
        // Percent-only frames carry no named stage (decoded as "unknown");
        // retain the last named stage instead of flashing "unknown" — see
        // lastNamedStage_ in the header.
        std::string stage = e.stage;
        if (stage.empty() || stage == "unknown") {
            if (!lastNamedStage_.empty()) stage = lastNamedStage_;
        } else {
            lastNamedStage_ = stage;
        }
        progressText_ = text + stage;
    }
    if (idChanged) queueRebuild();
    postWake();
}

void UpdatesVM::onCompleted(const core::TaskCompletedEvent& e) {
    if (!e.taskId.starts_with(kInstallTaskPrefix)) return;
    bool wasInstalling = false;
    {
        std::scoped_lock lock(textMutex_);
        wasInstalling = !installingCandidateId_.empty();
        installingCandidateId_.clear();
        progressText_.clear();
        lastNamedStage_.clear();  // next install must not inherit a stale stage
        // requestBanner_ deliberately untouched: a "post"-kind DeviceRequest
        // must outlive the operation, so clearing is EXPLICIT-DISMISS ONLY —
        // sanctioned narrowing of spec §9 "dismiss | resolution" (T13 ledger).
    }
    if (wasInstalling) queueRebuild();
    postWake();
}

void UpdatesVM::setRebuildHooks(std::function<void()> before, std::function<void()> after) {
    beforeRebuild_ = std::move(before);
    afterRebuild_ = std::move(after);
}

void UpdatesVM::rebuild() {
    if (beforeRebuild_) beforeRebuild_();
    const auto keep = selectedKey();
    snapshot_ = facade_.updatesSnapshot();
    pending_ = facade_.pendingUpdateActions();
    rows_.clear();
    rowRefs_.clear();
    rowData_.clear();

    struct RefPair {
        std::size_t pi = 0;
        std::size_t ci = 0;
    };
    std::vector<RefPair> available;
    std::vector<RefPair> installedFirmware;
    std::vector<RefPair> dkmsModules;

    for (std::size_t pi = 0; pi < snapshot_.size(); ++pi) {
        const auto& state = snapshot_[pi];
        for (std::size_t ci = 0; ci < state.candidates.size(); ++ci) {
            const auto& c = state.candidates[ci];
            if (c.candidateVersion && !c.candidateVersion->empty()) {
                available.push_back({pi, ci});
            } else if (state.providerId == "dkms") {
                dkmsModules.push_back({pi, ci});
            } else {
                installedFirmware.push_back({pi, ci});
            }
        }
    }

    const std::string activeInstallId = installingCandidateId();
    auto emitGroup = [&](const std::string& heading, const std::vector<RefPair>& refs) {
        if (refs.empty()) return;
        const std::string headerText =
            "── " + heading + " (" + std::to_string(refs.size()) + ") ──";
        rows_.push_back(headerText);
        rowRefs_.emplace_back(std::nullopt);
        rowData_.push_back(UpdateRowData{
            .isGroupHeader = true,
            .groupHeading = heading,
            .groupCount = refs.size(),
        });
        for (const auto& [pi, ci] : refs) {
            const auto& state = snapshot_[pi];
            const auto& c = state.candidates[ci];
            const std::string ver = versionCellFor(c);
            const std::string st = statusCellFor(c, state, pending_, activeInstallId);
            const UpdateRowState rowState =
                (state.refreshError || state.availability.error)
                    ? UpdateRowState::Error
                    : (c.candidateVersion ? UpdateRowState::Available : UpdateRowState::UpToDate);
            rows_.push_back("  " + formatRow(state.providerId, c.displayName, ver, st));
            rowRefs_.emplace_back(std::pair{pi, ci});
            rowData_.push_back(UpdateRowData{
                .isGroupHeader = false,
                .component = c.displayName,
                .provider = state.providerId,
                .versionText = ver,
                .statusText = st,
                .state = rowState,
                .ref = std::pair{pi, ci},
            });
        }
    };

    emitGroup("Available updates", available);
    emitGroup("Installed firmware", installedFirmware);
    emitGroup("DKMS modules", dkmsModules);

    observeAvailability(snapshot_);
    if (rows_.empty()) {
        auto pushMessage = [&](std::string msg) {
            rows_.push_back(msg);
            rowRefs_.emplace_back(std::nullopt);
            rowData_.push_back(UpdateRowData{
                .isMessage = true,
                .component = std::move(msg),
            });
        };
        if (const auto unsupported = unsupportedContent()) {
            pushMessage(*unsupported);
        } else if (snapshot_.empty()) {
            pushMessage(kLoadingRow);
        } else if (allProvidersAvailable(snapshot_)) {
            pushMessage(kPlaceholderRow);
        }
    }
    selected_ = rows_.empty() ? 0
                              : restoreSelection(rowRefs_, snapshot_, keep, selected_,
                                                 static_cast<int>(rows_.size()));
    if (afterRebuild_) afterRebuild_();
}

bool UpdatesVM::isHeader(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowRefs_.size())) return false;
    return !rowRefs_[static_cast<std::size_t>(row)].has_value();
}

const core::UpdateCandidate* UpdatesVM::selectedCandidate() const {
    if (selected_ < 0 || std::cmp_greater_equal(selected_, rowRefs_.size())) return nullptr;
    const auto& ref = rowRefs_[static_cast<std::size_t>(selected_)];
    if (!ref) return nullptr;
    return &snapshot_[ref->first].candidates[ref->second];
}

std::optional<UpdateRowState> UpdatesVM::stateForRow(int row) const {
    if (row < 0 || std::cmp_greater_equal(row, rowRefs_.size())) return std::nullopt;
    const auto& ref = rowRefs_[static_cast<std::size_t>(row)];
    if (!ref) return std::nullopt;  // placeholder row
    const auto& state = snapshot_[ref->first];
    if (state.refreshError || state.availability.error) return UpdateRowState::Error;
    return state.candidates[ref->second].candidateVersion ? UpdateRowState::Available
                                                          : UpdateRowState::UpToDate;
}

std::optional<std::pair<std::string, std::string>> UpdatesVM::selectedKey() const {
    if (selected_ < 0 || std::cmp_greater_equal(selected_, rowRefs_.size())) return std::nullopt;
    const auto& ref = rowRefs_[static_cast<std::size_t>(selected_)];
    if (!ref) return std::nullopt;
    return std::pair{snapshot_[ref->first].providerId,
                     snapshot_[ref->first].candidates[ref->second].id};
}

std::string UpdatesVM::columnHeader() const {
    return "  " + core::padToWidth("Src", kUpdateProviderCols, "") + " " +
           core::padToWidth("Component", kUpdateNameCols, "") + " " +
           core::padToWidth("Version", kUpdateVersionCols, "") + " Status";
}

std::string UpdatesVM::compactColumnHeader(std::size_t interiorCols) const {
    // At narrow terminal widths (e.g. 80x24 -> ~40-50 cols), prioritize
    // Component + Status over Src/Version so important states stay readable.
    const std::size_t usable = interiorCols > 4 ? interiorCols - 4 : 20;
    const std::size_t statusCols = std::clamp<std::size_t>(usable / 2, 16, 22);
    const std::size_t nameCols = usable > statusCols + 3 ? usable - statusCols - 3 : 10;
    return "  " + core::padToWidth("Component", nameCols, "") + " Status";
}

std::string UpdatesVM::compactRow(int row, std::size_t interiorCols) const {
    if (row < 0 || std::cmp_greater_equal(row, rowData_.size())) return "";
    const auto& rd = rowData_[static_cast<std::size_t>(row)];
    if (rd.isGroupHeader || rd.isMessage) {
        return rows_[static_cast<std::size_t>(row)];
    }
    const std::size_t usable = interiorCols > 4 ? interiorCols - 4 : 20;
    const std::size_t statusCols = std::clamp<std::size_t>(usable / 2, 16, 22);
    const std::size_t nameCols = usable > statusCols + 3 ? usable - statusCols - 3 : 10;
    std::string st = rd.statusText;
    if (st == "no known update (stale catalog)") st = "no known update";
    if (st == "installing — do not disconnect") st = "installing!";
    return "  " + core::padToWidth(rd.component, nameCols, "…") + " " + st;
}

void UpdatesVM::observeAvailability(const std::vector<core::UpdateProviderState>& snapshot) const {
    for (const auto& s : snapshot) {
        const auto backend = core::backendForProvider(s.providerId);
        if (!backend) continue;
        if (s.availability.available) {
            backendStatus_.observe(*backend, std::nullopt);
            continue;
        }
        // A provider that reports unavailable without an error still owes the
        // user a note; Io is the honest reading of "did not serve, no reason
        // given" and is what kindFor() maps to unreachable.
        backendStatus_.observe(*backend, s.availability.error.value_or(core::Error{
                                             .code = core::Error::Code::Io, .message = {}}));
    }
}

std::vector<BackendNote> UpdatesVM::availabilityNotes() const {
    // This view's OWN sources only. backendStatus_ is process-wide — it also
    // carries devmgrd and snapshots — and a note for a backend this view never
    // reads would explain an absence the user is not looking at. The membership
    // test is the same one observeAvailability() uses to feed it: a backend
    // identity that some update provider maps onto.
    std::vector<BackendNote> out;
    for (auto note : backendStatus_.notes())
        if (note.backend == core::BackendId::Fwupd || note.backend == core::BackendId::Dkms)
            out.push_back(std::move(note));
    return out;
}

// Every source of this view is an update provider, so one capability decides it.
// Fwupd names the sentence because firmware is what the view is for; a platform
// with no providers has no dkms either, and two sentences for one empty region
// would read as two separate problems.
std::optional<std::string> UpdatesVM::unsupportedContent() const {
    return unsupportedViewText(core::BackendId::Fwupd, !facade_.capabilities().updateProviders);
}

std::string UpdatesVM::banner() const {
    const auto snapshot = facade_.updatesSnapshot();
    observeAvailability(snapshot);
    std::string b;
    for (const auto& s : snapshot) {
        if (!b.empty()) b += " | ";
        b += availabilitySegment(s);
        // Per-provider notices (spec §8.3, e.g. stale-metadata / failed-history
        // hints) apply whether the provider is available or not — appended
        // unconditionally, in provider order, using secureBootLine's mid-cell
        // separator style.
        for (const auto& notice : s.availability.notices) b += " · " + notice;
    }
    if (facade_.rebootPendingEffective()) {
        if (!b.empty()) b += " | ";
        b += "reboot required";
    }
    const std::string sb = secureBootLine(facade_.systemInfo());
    return b.empty() ? sb : b + " | " + sb;
}

std::string UpdatesVM::requestBanner() const {
    std::scoped_lock lock(textMutex_);
    return requestBanner_;
}

void UpdatesVM::dismissRequest() {
    std::scoped_lock lock(textMutex_);
    requestBanner_.clear();
}

std::string UpdatesVM::installProgressText() const {
    std::scoped_lock lock(textMutex_);
    return progressText_;
}

bool UpdatesVM::installInProgress() const {
    if (facade_.installActive()) return true;
    std::scoped_lock lock(textMutex_);
    return !installingCandidateId_.empty();
}

std::string UpdatesVM::installingCandidateId() const {
    std::scoped_lock lock(textMutex_);
    return installingCandidateId_;
}

std::optional<std::string> UpdatesVM::selectedCandidateId() const {
    const auto key = selectedKey();
    if (!key) return std::nullopt;
    return key->first + ":" + key->second;
}

DetailDocument UpdatesVM::detailDocument() const {
    const auto* c = selectedCandidate();
    if (c == nullptr) return DetailDocument{.emptyMessage = "(no update selected)", .sections = {}};
    const auto& ref = rowRefs_[static_cast<std::size_t>(selected_)];
    const auto& providerState = snapshot_[ref->first];

    const std::string activeInstallId = installingCandidateId();
    const std::string shortStatus = statusCellFor(*c, providerState, pending_, activeInstallId);
    const std::string detailStatus =
        statusCellFor(*c, providerState, pending_, activeInstallId, /*detailed=*/true);

    DetailDocument doc;
    doc.headerTitle = c->displayName;
    doc.headerBadges.emplace_back(c->providerId);
    doc.headerBadges.emplace_back(shortStatus);
    if (c->facts.needsRebootAfterUpdate) doc.headerBadges.emplace_back("Reboot required");

    DetailSection mainSec{.title = "Update", .rows = {}};
    mainSec.rows.push_back(makeUpdateKvRow("Device", c->displayName));
    mainSec.rows.push_back(makeUpdateKvRow("Provider", c->providerId, /*monospace=*/true));
    mainSec.rows.push_back(makeUpdateKvRow("Current", c->currentVersion, /*monospace=*/true));
    if (c->candidateVersion) {
        mainSec.rows.push_back(
            makeUpdateKvRow("Candidate", *c->candidateVersion, /*monospace=*/true));
    }
    mainSec.rows.push_back(makeUpdateKvRow("Status", detailStatus));
    mainSec.rows.push_back(makeUpdateKvRow("Updatable", c->facts.updatable ? "yes" : "no"));
    if (c->facts.needsRebootAfterUpdate) {
        mainSec.rows.push_back(DetailRow{.label = "Risk",
                                         .value = "Reboot required after update",
                                         .kind = DetailRowKind::Warning,
                                         .monospace = false,
                                         .copyValue = std::nullopt});
    }
    doc.sections.push_back(std::move(mainSec));

    DetailSection metaSec{.title = "Metadata & verification", .rows = {}};
    if (!providerState.availability.notices.empty()) {
        for (const auto& notice : providerState.availability.notices) {
            metaSec.rows.push_back(DetailRow{.label = "Metadata",
                                             .value = notice,
                                             .kind = DetailRowKind::Warning,
                                             .monospace = false,
                                             .copyValue = notice});
        }
    } else {
        metaSec.rows.push_back(makeUpdateKvRow(
            "Metadata", providerState.availability.available ? "current" : "unavailable"));
    }
    if (c->releases.empty()) {
        metaSec.rows.push_back(makeUpdateKvRow(
            "Verification",
            c->providerId == "dkms" ? "Local DKMS tree" : "No pending release to verify"));
    } else {
        const bool local = hasLocalRelease(*c);
        metaSec.rows.push_back(makeUpdateKvRow(
            "Verification", local ? "Local cabinet available for verified install"
                                  : "Remote release (download and verify via fwupdmgr)"));
        if (!c->releases.front().checksum.empty()) {
            metaSec.rows.push_back(
                makeUpdateKvRow("Checksum", c->releases.front().checksum, /*monospace=*/true));
        }
    }
    doc.sections.push_back(std::move(metaSec));

    if (!c->details.empty()) {
        DetailSection propsSec{.title = "Properties", .rows = {}, .collapsedByDefault = false};
        for (const auto& [key, value] : c->details) {
            propsSec.rows.push_back(makeUpdateKvRow(key, value, /*monospace=*/true));
        }
        doc.sections.push_back(std::move(propsSec));
    }
    if (auto relSec = buildReleaseSection(*c); !relSec.rows.empty()) {
        doc.sections.push_back(std::move(relSec));
    }
    return doc;
}

std::vector<std::string> UpdatesVM::detailLines() const {
    const DetailDocument doc = detailDocument();
    if (doc.emptyMessage.has_value()) return {*doc.emptyMessage};
    std::vector<std::string> out;
    for (const auto& section : doc.sections) {
        for (const auto& row : section.rows) {
            if (row.label.empty()) {
                out.push_back(row.value);
            } else if (row.kind == DetailRowKind::ListItem) {
                out.push_back(row.label + " " + row.value);
            } else if (section.title == "Properties") {
                out.push_back(row.label + ": " + row.value);
            } else {
                std::string line = row.label + ":";
                if (line.size() < kUpdateDetailLabelWidth)
                    line.resize(kUpdateDetailLabelWidth, ' ');
                else
                    line += ' ';
                line += row.value;
                out.push_back(std::move(line));
            }
        }
    }
    return out;
}

std::optional<UpdatesVM::InstallArgs> UpdatesVM::selectedInstall() const {
    if (installInProgress()) return std::nullopt;
    if (selected_ < 0 || std::cmp_greater_equal(selected_, rowRefs_.size())) return std::nullopt;
    const auto& ref = rowRefs_[static_cast<std::size_t>(selected_)];
    if (!ref) return std::nullopt;  // placeholder row: never actionable (V1)
    const auto& state = snapshot_[ref->first];
    const auto& c = state.candidates[ref->second];
    // V1 gate: verb enabled only for an updatable candidate with a locally
    // resolvable release. Status-only providers (dkms) publish updatable=false
    // for every row, and the facade re-checks caps∋Install (defense in depth).
    if (!c.facts.updatable) return std::nullopt;
    const auto rel = std::ranges::find_if(c.releases, &core::ReleaseInfo::localCab);
    if (rel == c.releases.end()) return std::nullopt;
    return InstallArgs{.providerId = state.providerId,
                       .candidateId = c.id,
                       .release = rel->ref(),
                       .confirmText = confirmTextFor(c, *rel)};
}

}  // namespace devmgr::app
