#include "cli/src/cli.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <optional>
#include <ostream>
#include <string_view>

#include <nlohmann/json.hpp>

#include "devmgr/core/backend_wording.hpp"
#include "devmgr/core/device_detail_fields.hpp"
#include "devmgr/core/device_grouping.hpp"
#include "devmgr/core/device_json.hpp"
#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/diagnostic_report.hpp"
#include "devmgr/core/diagnostics.hpp"
#include "devmgr/core/hardware_history.hpp"
#include "devmgr/core/kernel_log.hpp"
#include "devmgr/core/models.hpp"
#include "devmgr/core/snapshot_history.hpp"
#include "devmgr/core/snapshot_json.hpp"
#include "devmgr/core/snapshot_models.hpp"
#include "devmgr/core/snapshot_presentation.hpp"
#include "devmgr/core/version.hpp"
#include "devmgr/pal/refusing_backends.hpp"

namespace devmgr::cli {
namespace {

// True when the Error means the daemon/helper is unreachable or could not be
// activated (exit 4), not a reached daemon that failed the op (exit 5). Shared
// with app/ in core::isDaemonUnreachableError so CLI and UI agree.
bool isDaemonUnavailableError(const core::Error& e) {
    return core::isDaemonUnreachableError(e);
}

// The inventory verbs are listed separately because they are a different
// contract: they read the platform directly, so they work with no helper
// running and on a platform that has none. They are appended to the usage text
// only when the running platform has a device enumerator (task 6.9) — usage
// must not advertise a verb the binary will refuse.
constexpr const char* kInventoryUsageText =
    "\n"
    "       devmgr devices <command>            (reads the system directly; no helper needed)\n"
    "  list [--filter <text>] [--view bus|type|connection|driver] [--json]\n"
    "                             list present devices (flat by default; --view groups by bus,\n"
    "                             type, connection, or driver; --json emits an array or groups)\n"
    "  show <id> [--json]         show one device's full record\n"
    "  drivers [--issues-only] [--json]\n"
    "                             audit bound, unbound, candidate, and problem drivers\n";

constexpr const char* kKernelLogUsageText =
    "  log <id> [--limit N] [--after SEQ] [--json]\n"
    "                             show kernel log messages correlated with one device\n";

constexpr const char* kUsageText =
    "usage: devmgr [--bus system|session] snapshot <command>\n"
    "  list [--json]              list snapshots (short id, date, trigger, reason)\n"
    "  history [--json]           list snapshots as a parent chain (HEAD, last good marked)\n"
    "  create [--label <text>]    take a manual snapshot, print its id\n"
    "  diff <a> [<b>] [--json]    show what changed between <a> and <b> (<b> omitted = live "
    "state)\n"
    "  restore [--preview] <id>   restore a snapshot, or --preview to show the change without "
    "restoring\n"
    "  delete <id>                delete a snapshot (id may be any unique prefix)\n"
    "\n"
    "       devmgr doctor [--json]              (diagnostic & rescue check; works without GUI or "
    "daemon)\n"
    "       devmgr report [--format markdown|json] [--output <path>] [--no-redact]\n"
    "       devmgr history capture|list|diff [--store <dir>] [--json]\n"
    "       devmgr modules list|show ...        (read-only loaded modules & info)\n"
    "       devmgr updates list [--json]        (read-only firmware & DKMS status)\n";

// Scoped usage: a user who typed `snapshot` and got the arguments wrong is
// asking about snapshots, so the snapshot table is the answer.
int usage(std::ostream& err) {
    err << kUsageText;
    return kUsage;
}

// Full usage, for the top level where the user has not named a family yet. The
// inventory table appears only when the running platform has a device
// enumerator, so usage never advertises a verb this binary would refuse
// (task 6.9).
int topLevelUsage(std::ostream& err, bool inventoryOffered, bool kernelLogOffered = false) {
    err << kUsageText;
    if (inventoryOffered) {
        err << kInventoryUsageText;
        if (kernelLogOffered) err << kKernelLogUsageText;
    }
    return kUsage;
}

int exitCodeFor(const core::Error& e) {
    switch (e.code) {
        case core::Error::Code::Permission:
            return kNotAuthorized;  // polkit refusal
        case core::Error::Code::NotFound:
            return kNotFound;  // no snapshot with that id
        case core::Error::Code::InvalidArgs:
            return kUsage;  // malformed argument — the caller's mistake, not the daemon's
        case core::Error::Code::Busy:
        case core::Error::Code::Io:
            // Busy (no-reply/timeout) and daemon-unavailable Io failures both mean
            // "could not reach or activate the daemon" → kUnreachable; any other Io
            // failure is a reached daemon that failed the op → kFailed.
            return isDaemonUnavailableError(e) ? kUnreachable : kFailed;
        default:  // Unsupported (api too old), Conflict, Network → operation failed
            return kFailed;
    }
}

// One-line stderr error (spec: "Errors print to stderr, one line, no stack
// traces"), returning the mapped exit code.
int reportError(std::ostream& err, const core::Error& e) {
    err << "devmgr: " << e.message << "\n";
    return exitCodeFor(e);
}

// Local date-time cell, same shape as the VM row (snapshot-ui spec): the CLI
// prints daemon metadata directly rather than through the VM, so it re-derives
// the cell here instead of linking the app layer.
std::string localDateTime(std::int64_t utcSeconds) {
    const auto t = static_cast<std::time_t>(utcSeconds);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &t) != 0) return "?";
#else
    if (localtime_r(&t, &local) == nullptr) return "?";
#endif
    static constexpr std::size_t kTimeBufferSize = 20;  // "YYYY-mm-dd HH:MM" + NUL
    std::array<char, kTimeBufferSize> buffer{};
    if (std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d %H:%M", &local) == 0) return "?";
    return {buffer.data()};
}

std::string reasonCell(const core::SnapshotMeta& m) {
    if (m.reason.verb.empty()) return m.reason.subject;  // manual: the label
    if (m.reason.subject.empty()) return m.reason.verb;
    return m.reason.verb + " " + m.reason.subject;
}

std::string listRow(const core::SnapshotMeta& m) {
    std::string row = core::snapshotShortId(m.id) + "  " + localDateTime(m.createdAtUtc) + "  " +
                      to_string(m.trigger) + "  " + reasonCell(m);
    if (m.health != core::SnapshotHealth::Ok) row += "  (" + std::string(to_string(m.health)) + ")";
    return row;
}

// Resolves an id or unique-prefix to a full snapshot id. On no/ambiguous match
// or a failed list it writes the error, sets `code`, and returns nullopt (spec
// "Ambiguous prefix": list the matches and change nothing).
std::optional<std::string> resolveId(pal::IPrivilegedChannel& channel, const std::string& prefix,
                                     std::ostream& err, int& code) {
    auto metas = channel.snapshotList();
    if (!metas) {
        code = reportError(err, metas.error());
        return std::nullopt;
    }
    std::vector<std::string> matches;
    for (const auto& m : *metas)
        if (m.id.starts_with(prefix)) matches.push_back(m.id);
    if (matches.empty()) {
        err << "devmgr: no snapshot matches id '" << prefix << "'\n";
        code = kNotFound;
        return std::nullopt;
    }
    if (matches.size() > 1) {
        err << "devmgr: id '" << prefix << "' is ambiguous, matches:\n";
        for (const auto& id : matches) err << "  " << id << "\n";
        code = kNotFound;
        return std::nullopt;
    }
    return matches.front();
}

// The verb helpers below take (out, err) — stdout for results, stderr for
// errors. NOLINT: the two same-type stream refs are the two well-known standard
// streams (daemon/src convention), not an accidental-swap hazard.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
int doList(pal::IPrivilegedChannel& channel, const std::vector<std::string>& rest,
           std::ostream& out, std::ostream& err) {
    bool json = false;
    for (const auto& a : rest) {
        if (a == "--json") {
            json = true;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return usage(err);
        }
    }
    auto metas = channel.snapshotList();
    if (!metas) return reportError(err, metas.error());
    if (json) {
        out << core::snapshotListToJson(*metas) << "\n";
        return kOk;
    }
    if (metas->empty()) {
        out << "(no snapshots)\n";
        return kOk;
    }
    for (const auto& m : *metas) out << listRow(m) << "\n";
    return kOk;
}

// Parent-chain listing (snapshot-history spec). Order and markers come from the
// same core::buildSnapshotChain the GUI/TUI use, so the three surfaces agree on
// chain order, HEAD, and last-good. Rows stay flat (no indentation): chain
// position is carried by the word markers, which read unambiguously in a
// pipe/redirect where indentation would not. `--json` yields the raw metadata
// array — id + parent are all a script needs to rebuild the chain itself
// (design decision 2: no new IPC, chain is derived).
int doHistory(pal::IPrivilegedChannel& channel, const std::vector<std::string>& rest,
              std::ostream& out, std::ostream& err) {
    bool json = false;
    for (const auto& a : rest) {
        if (a == "--json") {
            json = true;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return usage(err);
        }
    }
    auto metas = channel.snapshotList();
    if (!metas) return reportError(err, metas.error());
    if (json) {
        out << core::snapshotListToJson(*metas) << "\n";
        return kOk;
    }
    if (metas->empty()) {
        out << "(no snapshots)\n";
        return kOk;
    }
    for (const auto& row : core::buildSnapshotChain(*metas))
        out << listRow(row.meta) << core::chainMarkers(row) << "\n";
    return kOk;
}

int doCreate(pal::IPrivilegedChannel& channel, const std::vector<std::string>& rest,
             std::ostream& out, std::ostream& err) {
    std::string label;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == "--label") {
            if (i + 1 >= rest.size()) {
                err << "devmgr: --label needs a value\n";
                return usage(err);
            }
            label = rest[++i];
        } else {
            err << "devmgr: unexpected argument '" << rest[i] << "'\n";
            return usage(err);
        }
    }
    auto id = channel.snapshotCreate(label);
    if (!id) return reportError(err, id.error());
    out << *id << "\n";
    return kOk;
}

void printOutcome(std::ostream& out, const core::RestoreOutcome& o) {
    out << "restored " << core::snapshotShortId(o.snapshotId) << " (safety snapshot "
        << core::snapshotShortId(o.safetySnapshotId) << ")\n";
    if (o.items.empty()) {
        out << "  (state already matched; no changes needed)\n";
        return;
    }
    for (const auto& i : o.items) {
        out << "  " << i.status << "  " << i.action << "  " << i.subject;
        if (!i.detail.empty()) out << " — " << i.detail;
        out << "\n";
    }
}

// Splits `rest` into positional ids and a set of recognized flags. Ids are hex
// prefixes and never start with "--", so a leading-dash token that is not a
// known flag is a usage error rather than an id.
struct ParsedArgs {
    std::vector<std::string> positionals;
    bool ok = true;
};
ParsedArgs splitArgs(const std::vector<std::string>& rest, std::ostream& err,
                     const std::function<bool(const std::string&)>& takeFlag) {
    ParsedArgs parsed;
    for (const auto& a : rest) {
        if (takeFlag(a)) continue;
        if (a.starts_with("--")) {
            err << "devmgr: unexpected argument '" << a << "'\n";
            parsed.ok = false;
            return parsed;
        }
        parsed.positionals.push_back(a);
    }
    return parsed;
}

// diff <a> [<b>] [--json]: <b> omitted diffs <a> against live state. Read-only
// and polkit-free (parity with list). Identical payloads print the explicit
// "No differences." line core::diffLines emits — not an empty result.
int doDiff(pal::IPrivilegedChannel& channel, const std::vector<std::string>& rest,
           std::ostream& out, std::ostream& err) {
    bool json = false;
    auto args = splitArgs(rest, err, [&](const std::string& a) {
        if (a != "--json") return false;
        json = true;
        return true;
    });
    if (!args.ok) return usage(err);
    if (args.positionals.empty() || args.positionals.size() > 2) {
        err << "usage: devmgr snapshot diff <a> [<b>]\n";
        return kUsage;
    }
    int code = kOk;
    auto baseFull = resolveId(channel, args.positionals[0], err, code);
    if (!baseFull) return code;
    std::string targetFull;  // empty ⇒ diff against live state
    if (args.positionals.size() == 2) {
        auto t = resolveId(channel, args.positionals[1], err, code);
        if (!t) return code;
        targetFull = *t;
    }
    auto diff = channel.snapshotDiff(*baseFull, targetFull);
    if (!diff) return reportError(err, diff.error());
    if (json) {
        out << core::snapshotDiffToJson(*diff) << "\n";
        return kOk;
    }
    for (const auto& line : core::diffLines(*diff)) out << line << "\n";
    return kOk;
}

// restore --preview: the diff against live state plus the partial-convergence
// note, sharing core wording with the GUI/TUI preview. Restores nothing and
// exits 0, so it is safe to run before a scripted recovery.
int printRestorePreview(pal::IPrivilegedChannel& channel, const std::string& id, std::ostream& out,
                        std::ostream& err) {
    auto diff = channel.snapshotDiff(id, "");  // "" ⇒ live state
    if (!diff) return reportError(err, diff.error());
    out << "Restore preview for " << core::snapshotShortId(id) << " (nothing is restored):\n";
    for (const auto& line : core::restorePreviewChangeLines(*diff)) out << line << "\n";
    out << "\n" << core::restorePreviewConvergenceNote() << "\n";
    return kOk;
}

int doRestore(pal::IPrivilegedChannel& channel, const std::vector<std::string>& rest,
              std::ostream& out, std::ostream& err) {
    bool preview = false;
    auto args = splitArgs(rest, err, [&](const std::string& a) {
        if (a != "--preview") return false;
        preview = true;
        return true;
    });
    if (!args.ok) return usage(err);
    if (args.positionals.size() != 1 || args.positionals.front().empty()) {
        err << "usage: devmgr snapshot restore [--preview] <id>\n";
        return kUsage;
    }
    int code = kOk;
    auto full = resolveId(channel, args.positionals.front(), err, code);
    if (!full) return code;
    if (preview) return printRestorePreview(channel, *full, out, err);
    auto outcome = channel.snapshotRestore(*full);
    if (!outcome) return reportError(err, outcome.error());
    printOutcome(out, *outcome);
    return kOk;
}

int doDelete(pal::IPrivilegedChannel& channel, const std::vector<std::string>& rest,
             std::ostream& out, std::ostream& err) {
    if (rest.size() != 1 || rest.front().empty()) {
        err << "usage: devmgr snapshot delete <id>\n";
        return kUsage;
    }
    int code = kOk;
    auto full = resolveId(channel, rest.front(), err, code);
    if (!full) return code;
    auto r = channel.snapshotDelete(*full);
    if (!r) return reportError(err, r.error());
    out << "deleted " << core::snapshotShortId(*full) << "\n";
    return kOk;
}

// ---- Inventory verbs (design D6) -------------------------------------------
//
// These read IDeviceEnumerator directly: no privileged channel, no daemon, no
// polkit. kUnreachable and kNotAuthorized are therefore structurally
// unreachable for them, which is the point — a user with a dead helper can
// still see what hardware is present.

// One list row: the canonical name and bus label the GUI and TUI show for the
// same device, byte for byte (cli-inventory: "Command-line output matches the
// other surfaces"). Composed here, but not SPELLED here — every user-visible
// word comes from a shared presentation helper.
std::string deviceRow(const core::Device& d) {
    return core::displayDeviceName(d) + "  [" + core::displayBus(d.bus) + "]  " +
           std::string(core::to_string(d.status)) + "  " + d.id.value;
}

std::string groupedDeviceRow(const core::GroupedDeviceRow& row, const core::Device& d) {
    return "  " + row.rowLabel + "  [" + core::displayBus(d.bus) + "]  " +
           std::string(core::to_string(d.status)) + "  " + d.id.value;
}

// Enumeration failed: the caller must be able to tell that from "the query ran
// and found nothing" (task 6.6). A failure prints to stderr and returns
// kFailed; it never prints an empty list and returns success.
int reportEnumerationFailure(std::ostream& err, const core::Error& e) {
    err << "devmgr: cannot read devices: " << e.message << "\n";
    return kFailed;
}

struct DevicesListOptions {
    bool json = false;
    std::optional<std::string> filter;
    std::optional<core::DeviceView> view;
};

bool hasOptionValue(const std::vector<std::string>& args, std::size_t index) {
    return index + 1 < args.size() && (args[index + 1].empty() || args[index + 1][0] != '-');
}

std::optional<core::DeviceView> parseDeviceViewValue(std::string_view value) {
    if (value == "bus") return core::DeviceView::Bus;
    if (value == "type") return core::DeviceView::Type;
    if (value == "connection") return core::DeviceView::Connection;
    if (value == "driver") return core::DeviceView::Driver;
    return std::nullopt;
}

bool consumeOptionValue(const std::vector<std::string>& args, std::size_t& index,
                        std::string_view flag, bool alreadySet, std::string& outValue,
                        std::ostream& err) {
    if (alreadySet) {
        err << "devmgr: " << flag << " may only be specified once\n";
        return false;
    }
    if (!hasOptionValue(args, index)) {
        err << "devmgr: " << flag << " needs a value\n";
        return false;
    }
    outValue = args[++index];
    return true;
}

bool parseViewOption(const std::vector<std::string>& args, std::size_t& index,
                     std::optional<core::DeviceView>& view, std::ostream& err) {
    std::string value;
    if (!consumeOptionValue(args, index, "--view", view.has_value(), value, err)) return false;
    view = parseDeviceViewValue(value);
    if (!view.has_value()) {
        err << "devmgr: --view must be bus, type, connection, or driver\n";
        return false;
    }
    return true;
}

std::optional<DevicesListOptions> parseDevicesListOptions(const std::vector<std::string>& rest,
                                                          std::ostream& err) {
    DevicesListOptions opts;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string& arg = rest[i];
        if (arg == "--json") {
            opts.json = true;
            continue;
        }
        if (arg == "--filter") {
            std::string value;
            if (!consumeOptionValue(rest, i, "--filter", opts.filter.has_value(), value, err))
                return std::nullopt;
            opts.filter = std::move(value);
            continue;
        }
        if (arg == "--view") {
            if (!parseViewOption(rest, i, opts.view, err)) return std::nullopt;
            continue;
        }
        err << "devmgr: unexpected argument '" << arg << "'\n";
        return std::nullopt;
    }
    return opts;
}

int renderGroupedDevicesList(const std::vector<core::Device>& devices, core::DeviceView view,
                             std::string_view filterText, bool json, std::ostream& out) {
    const auto index = core::buildDeviceSnapshotIndex(devices);
    const auto groups = core::groupDevices(devices, index, view, filterText);
    if (json) {
        out << core::deviceGroupsToJson(devices, groups) << "\n";
        return kOk;
    }
    if (devices.empty()) {
        out << "(no devices)\n";
        return kOk;
    }
    if (groups.empty()) {
        out << core::noDevicesMatchText(filterText) << "\n";
        return kOk;
    }
    for (const auto& group : groups) {
        out << core::groupHeadingRow(group.heading) << "\n";
        for (const auto& row : group.rows) {
            if (row.depth > 0) out << std::string(static_cast<std::size_t>(row.depth) * 2, ' ');
            out << groupedDeviceRow(row, devices[row.deviceIndex]) << "\n";
        }
    }
    return kOk;
}

int renderFlatDevicesList(const std::vector<core::Device>& devices, std::string_view filterText,
                          bool json, std::ostream& out) {
    // Legacy flat path when neither --view nor a nonempty --filter is active.
    if (filterText.empty()) {
        if (json) {
            out << core::deviceListToJson(devices) << "\n";
            return kOk;
        }
        if (devices.empty()) {
            out << "(no devices)\n";
            return kOk;
        }
        for (const auto& d : devices) out << deviceRow(d) << "\n";
        return kOk;
    }

    // Flat filtered subsequence in platform enumeration order (no sorting,
    // grouping, parent omission, or label suffixes).
    const auto index = core::buildDeviceSnapshotIndex(devices);
    const auto matched = core::filterDeviceIndices(index, filterText);
    if (json) {
        std::vector<core::Device> filtered;
        filtered.reserve(matched.size());
        for (const std::size_t idx : matched) filtered.push_back(devices[idx]);
        out << core::deviceListToJson(filtered) << "\n";
        return kOk;
    }
    if (devices.empty()) {
        out << "(no devices)\n";
        return kOk;
    }
    if (matched.empty()) {
        out << core::noDevicesMatchText(filterText) << "\n";
        return kOk;
    }
    for (const std::size_t idx : matched) out << deviceRow(devices[idx]) << "\n";
    return kOk;
}

int doDevicesList(pal::IDeviceEnumerator& enumerator, const std::vector<std::string>& rest,
                  std::ostream& out, std::ostream& err) {
    const auto opts = parseDevicesListOptions(rest, err);
    if (!opts) return kUsage;

    auto devices = enumerator.enumerate();
    if (!devices) return reportEnumerationFailure(err, devices.error());

    const std::string filterText = opts->filter.value_or("");
    if (opts->view.has_value()) {
        return renderGroupedDevicesList(*devices, *opts->view, filterText, opts->json, out);
    }
    return renderFlatDevicesList(*devices, filterText, opts->json, out);
}

// The full record for one device, as label/value rows. The shared detail-field
// vocabulary supplies the rows that come from the property map, under the same
// labels and in the same order the GUI and TUI use (task 5a.5) — the CLI
// authors none of them and reads no raw platform key.
void writeDeviceDetail(std::ostream& out, const core::Device& d,
                       std::span<const core::Device> allDevices) {
    out << "Name:     " << core::displayDeviceName(d) << "\n";
    out << "Id:       " << d.id.value << "\n";
    out << "Bus:      " << core::displayBus(d.bus) << "\n";
    out << "Status:   " << core::to_string(d.status) << "\n";
    // Absent properties are omitted rather than blanked, the same rule the
    // detail panes follow (ui-accessibility).
    const auto row = [&out](const char* label, const std::string& value) {
        if (!value.empty()) out << label << value << "\n";
    };
    const auto fields = core::detailFields(d);
    const auto published = [&fields](core::DetailField field) {
        return std::ranges::any_of(fields, [field](const auto& f) { return f.field == field; });
    };
    if (!published(core::DetailField::DeviceInstanceId)) row("Identity: ", d.nativeId);
    if (!d.vendorId.empty() || !d.productId.empty())
        out << "VID:PID:  " << d.vendorId << ":" << d.productId << "\n";
    row("Serial:   ", d.serial);
    if (d.boundDriver.has_value() && !published(core::DetailField::Driver))
        out << "Driver:   " << *d.boundDriver << "\n";
    if (!published(core::DetailField::HardwareIds)) row("Hardware ID: ", d.hardwareId);
    if (d.parent.has_value()) out << "Parent:   " << d.parent->value << "\n";
    for (const auto& field : fields) out << field.label << ": " << field.value << "\n";

    // Read-only hardware diagnostics (S05 / diag-hardware), omitted cleanly when absent.
    if (d.problem.has_value()) {
        out << "Problem:  " << d.problem->summary << "\n";
        if (!d.problem->guidance.empty()) out << "Guidance: " << d.problem->guidance << "\n";
    }
    if (d.pcieLink.has_value()) {
        const auto j = core::judgePcieLink(*d.pcieLink);
        out << "PCIe link:   " << j.linkSummary << "\n";
        out << "PCIe status: " << j.statusLabel << "\n";
        if (j.speedNote.has_value()) out << "PCIe note:   " << *j.speedNote << "\n";
    }
    if (const auto iommu = core::summarizeIommuGroup(d, allDevices)) {
        out << "IOMMU group: Group " << iommu->groupId << " (" << iommu->totalMemberCount
            << (iommu->totalMemberCount == 1 ? " device)\n" : " devices)\n");
        if (!iommu->peerNames.empty() || iommu->unlistedCount > 0) {
            out << "IOMMU peers: ";
            for (std::size_t i = 0; i < iommu->peerNames.size(); ++i) {
                if (i > 0) out << ", ";
                out << iommu->peerNames[i];
            }
            if (iommu->unlistedCount > 0) {
                if (!iommu->peerNames.empty()) out << " ";
                out << "(+" << iommu->unlistedCount
                    << (iommu->unlistedCount == 1 ? " device not listed)" : " devices not listed)");
            }
            out << "\n";
        }
    }
    if ((!d.boundDriver || d.boundDriver->empty()) && d.aliasModules && !d.aliasModules->empty()) {
        out << "Candidate modules: ";
        for (std::size_t i = 0; i < d.aliasModules->size(); ++i) {
            if (i > 0) out << ", ";
            out << (*d.aliasModules)[i];
        }
        out << "\n";
    }
}

int doDevicesShow(pal::IDeviceEnumerator& enumerator, const std::vector<std::string>& rest,
                  std::ostream& out, std::ostream& err) {
    bool json = false;
    std::optional<std::string> id;
    for (const auto& a : rest) {
        if (a == "--json") {
            json = true;
        } else if (!id) {
            id = a;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return kUsage;
        }
    }
    if (!id) {
        err << "devmgr: devices show needs a device id\n";
        return kUsage;
    }
    auto devices = enumerator.enumerate();
    if (!devices) return reportEnumerationFailure(err, devices.error());
    const auto match =
        std::ranges::find_if(*devices, [&id](const core::Device& d) { return d.id.value == *id; });
    if (match == devices->end()) {
        err << "devmgr: no device matches id '" << *id << "'\n";
        return kNotFound;
    }
    if (json) {
        out << core::deviceToJson(*match) << "\n";
        return kOk;
    }
    writeDeviceDetail(out, *match, *devices);
    return kOk;
}

template <typename UInt>
std::optional<UInt> parseUnsignedArg(std::string_view text) {
    if (text.empty()) return std::nullopt;
    UInt value = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value, 10);
    if (ec != std::errc{} || ptr != end) return std::nullopt;
    return value;
}

int doDevicesLog(const Context& context, const std::vector<std::string>& rest, std::ostream& out,
                 std::ostream& err) {
    if (!context.capabilities.kernelLog) {
        err << "devmgr: device kernel logs are not available on this platform\n";
        return kFailed;
    }
    bool json = false;
    std::optional<std::string> id;
    core::KernelLogQuery query;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if (a == "--json") {
            json = true;
        } else if (a == "--limit") {
            if (i + 1 >= rest.size()) {
                err << "devmgr: --limit needs a value\n";
                return kUsage;
            }
            const auto parsed = parseUnsignedArg<std::uint32_t>(rest[++i]);
            if (!parsed || *parsed == 0U) {
                err << "devmgr: --limit must be a positive integer\n";
                return kUsage;
            }
            query.limit = *parsed;
        } else if (a == "--after") {
            if (i + 1 >= rest.size()) {
                err << "devmgr: --after needs a sequence number\n";
                return kUsage;
            }
            const auto parsed = parseUnsignedArg<std::uint64_t>(rest[++i]);
            if (!parsed) {
                err << "devmgr: --after must be a non-negative integer\n";
                return kUsage;
            }
            query.fromStart = false;
            query.afterSeq = *parsed;
        } else if (a.starts_with("--")) {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return kUsage;
        } else if (!id) {
            id = a;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return kUsage;
        }
    }
    if (!id) {
        err << "devmgr: devices log needs a device id\n";
        return kUsage;
    }

    auto devices = context.enumerator.enumerate();
    if (!devices) return reportEnumerationFailure(err, devices.error());
    const auto match =
        std::ranges::find_if(*devices, [&id](const core::Device& d) { return d.id.value == *id; });
    if (match == devices->end()) {
        err << "devmgr: no device matches id '" << *id << "'\n";
        return kNotFound;
    }

    auto reply = context.kernelLog.readDeviceLogs(match->nativeId, query);
    if (!reply && reply.error().code == core::Error::Code::Permission &&
        context.capabilities.privilegedChannel) {
        reply = context.channel.readDeviceLogs(match->nativeId, query, /*interactive=*/true);
    }
    if (!reply) return reportError(err, reply.error());

    if (json) {
        out << core::kernelLogReplyToJson(*reply) << "\n";
        return kOk;
    }
    out << core::kKernelLogScopeSentence << "\n";
    if (reply->meta.lost) {
        out << "Note: unread kernel log records were overwritten before this read.\n";
    }
    if (reply->meta.keySetTruncated) {
        out << "Note: device child-node walk hit its safety limit; some child keys may be "
               "omitted.\n";
    }
    if (reply->meta.truncated) {
        out << "Note: more matching records exist; showing up to " << query.limit << " records.\n";
    }
    if (reply->records.empty()) {
        out << "(no matching kernel log records)\n";
    } else {
        for (const auto& r : reply->records) out << core::formatKernelLogRecord(r) << "\n";
    }
    if (reply->meta.nextSeq) {
        out << "Next cursor: " << *reply->meta.nextSeq << "\n";
    }
    return kOk;
}

int doDoctor(const Context& context, const std::vector<std::string>& rest, std::ostream& out,
             std::ostream& err) {
    bool json = false;
    for (const auto& a : rest) {
        if (a == "--json") {
            json = true;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            err << "usage: devmgr doctor [--json]\n";
            return kUsage;
        }
    }

    const auto& caps = context.capabilities;
    nlohmann::ordered_json report;
    report["version"] = core::versionLine("devmgr");
    report["capabilities"] = {
        {"device_enumeration", caps.deviceEnumeration},
        {"hotplug", caps.hotplug},
        {"device_control", caps.deviceControl},
        {"driver_management", caps.driverManagement},
        {"privileged_channel", caps.privilegedChannel},
        {"update_providers", caps.updateProviders},
        {"criticality_probing", caps.criticalityProbing},
        {"system_info", caps.systemInfo},
        {"kernel_log", caps.kernelLog},
    };

    std::vector<std::string> issues;
    bool localFailure = false;

    // 1. System posture (read-only, no daemon needed).
    nlohmann::ordered_json sysJson;
    if (caps.systemInfo) {
        if (auto info = context.systemInfo.query()) {
            sysJson["status"] = "ok";
            sysJson["os_version"] = info->osVersion;
            sysJson["kernel_version"] = info->kernelVersion;
            if (info->secureBoot.has_value()) {
                sysJson["secure_boot"] = *info->secureBoot ? "enabled" : "disabled";
            } else {
                sysJson["secure_boot"] = "unknown";
            }
            sysJson["lockdown_mode"] = info->lockdownMode;
            sysJson["reboot_pending"] = info->rebootPending;
        } else {
            sysJson["status"] = "error";
            sysJson["error"] = info.error().message;
            issues.push_back("system info unavailable: " + info.error().message);
        }
    } else {
        sysJson["status"] = "unsupported";
    }
    report["system"] = std::move(sysJson);

    // 2. Device inventory & hardware diagnostic summary (read-only, no daemon).
    nlohmann::ordered_json devJson;
    if (caps.deviceEnumeration) {
        if (auto devices = context.enumerator.enumerate()) {
            std::size_t disabledCount = 0;
            std::size_t errorCount = 0;
            std::size_t pcieDegraded = 0;
            std::size_t pcieSlotLimited = 0;
            std::size_t problemCount = 0;
            std::size_t unboundWithCandidate = 0;
            std::size_t unboundNoDriver = 0;
            for (const auto& d : *devices) {
                if (d.status == core::DeviceStatus::Disabled) ++disabledCount;
                if (d.status == core::DeviceStatus::Error) ++errorCount;
                if (d.problem.has_value()) ++problemCount;
                if (d.pcieLink.has_value()) {
                    const auto v = core::judgePcieLink(*d.pcieLink).verdict;
                    if (v == core::PcieLinkVerdict::Degraded) ++pcieDegraded;
                    if (v == core::PcieLinkVerdict::LimitedBySlot) ++pcieSlotLimited;
                }
                const auto badge =
                    core::judgeDriverBadge(d, d.status == core::DeviceStatus::Disabled
                                                  ? core::DisabledLookupState::Disabled
                                                  : core::DisabledLookupState::NotDisabled);
                if (badge == core::DriverDiagnosticBadge::NotBoundModuleAvailable)
                    ++unboundWithCandidate;
                if (badge == core::DriverDiagnosticBadge::NoDriverInKernel) ++unboundNoDriver;
            }
            devJson["status"] = "ok";
            devJson["total"] = devices->size();
            devJson["disabled"] = disabledCount;
            devJson["error"] = errorCount;
            devJson["problem_codes"] = problemCount;
            devJson["pcie_degraded"] = pcieDegraded;
            devJson["pcie_slot_limited"] = pcieSlotLimited;
            devJson["unbound_with_candidate_module"] = unboundWithCandidate;
            devJson["unbound_no_kernel_driver"] = unboundNoDriver;

            if (errorCount > 0) {
                issues.push_back(std::to_string(errorCount) + " device(s) in error state");
            }
            if (problemCount > 0) {
                issues.push_back(std::to_string(problemCount) +
                                 " device(s) reporting hardware problem codes");
            }
            if (pcieDegraded > 0) {
                issues.push_back(std::to_string(pcieDegraded) +
                                 " PCIe device(s) running at degraded link width");
            }
            if (unboundWithCandidate > 0) {
                issues.push_back(std::to_string(unboundWithCandidate) +
                                 " unbound device(s) have a matching kernel module available");
            }
        } else {
            localFailure = true;
            devJson["status"] = "error";
            devJson["error"] = devices.error().message;
            issues.push_back("device enumeration failed: " + devices.error().message);
        }
    } else {
        devJson["status"] = "unsupported";
    }
    report["devices"] = std::move(devJson);

    // 3. Privileged helper (devmgrd) reachability — read-only, never prompts Polkit.
    nlohmann::ordered_json daemonJson;
    if (caps.privilegedChannel) {
        if (auto snaps = context.channel.snapshotList()) {
            daemonJson["state"] = "reachable";
            daemonJson["snapshot_count"] = snaps->size();
        } else if (isDaemonUnavailableError(snaps.error())) {
            daemonJson["state"] = "unreachable";
            daemonJson["detail"] = snaps.error().message;
            issues.push_back("devmgrd helper unreachable (read-only diagnostics still work): " +
                             snaps.error().message);
        } else {
            daemonJson["state"] = "degraded";
            daemonJson["detail"] = snaps.error().message;
            issues.push_back("devmgrd helper degraded: " + snaps.error().message);
        }
    } else {
        daemonJson["state"] = "unsupported";
    }
    report["daemon"] = std::move(daemonJson);

    // 4. Update providers (read-only availability probe).
    auto provArray = nlohmann::ordered_json::array();
    for (pal::IUpdateProvider* provider : context.updateProviders) {
        if (provider == nullptr) continue;
        const auto avail = provider->availability();
        const std::string statusStr = avail.available ? "available" : "unavailable";
        nlohmann::ordered_json pj{{"id", provider->providerId()}, {"state", statusStr}};
        if (avail.version && !avail.version->empty()) pj["version"] = *avail.version;
        if (avail.error && !avail.error->message.empty()) pj["reason"] = avail.error->message;
        if (!avail.notices.empty()) pj["notices"] = avail.notices;
        provArray.push_back(std::move(pj));
        if (!avail.available) {
            issues.push_back(
                "update provider '" + provider->providerId() + "' is unavailable" +
                (avail.error && !avail.error->message.empty() ? ": " + avail.error->message : ""));
        }
    }
    report["update_providers"] = std::move(provArray);
    report["issues"] = issues;

    if (json) {
        out << report.dump(2) << "\n";
        return localFailure ? kFailed : kOk;
    }

    out << "Cross-Device Manager Doctor (" << report["version"].get<std::string>() << ")\n";
    out << "\nSystem:\n";
    if (report["system"]["status"] == "ok") {
        out << "  OS:           " << report["system"]["os_version"].get<std::string>() << "\n";
        out << "  Kernel:       " << report["system"]["kernel_version"].get<std::string>() << "\n";
        out << "  Secure Boot:  " << report["system"]["secure_boot"].get<std::string>() << "\n";
        out << "  Lockdown:     " << report["system"]["lockdown_mode"].get<std::string>() << "\n";
        out << "  Reboot pend.: " << (report["system"]["reboot_pending"].get<bool>() ? "yes" : "no")
            << "\n";
    } else {
        out << "  Status:       " << report["system"]["status"].get<std::string>() << "\n";
    }

    out << "\nDaemon (devmgrd):\n";
    out << "  State:        " << report["daemon"]["state"].get<std::string>() << "\n";
    if (report["daemon"].contains("snapshot_count")) {
        out << "  Snapshots:    " << report["daemon"]["snapshot_count"].get<std::size_t>() << "\n";
    }
    if (report["daemon"].contains("detail")) {
        out << "  Detail:       " << report["daemon"]["detail"].get<std::string>() << "\n";
    }

    out << "\nDevices:\n";
    if (report["devices"]["status"] == "ok") {
        out << "  Total:        " << report["devices"]["total"].get<std::size_t>() << "\n";
        out << "  Disabled:     " << report["devices"]["disabled"].get<std::size_t>() << "\n";
        out << "  Errors:       " << report["devices"]["error"].get<std::size_t>() << "\n";
        out << "  Problem code: " << report["devices"]["problem_codes"].get<std::size_t>() << "\n";
        out << "  PCIe degrad.: " << report["devices"]["pcie_degraded"].get<std::size_t>() << "\n";
        out << "  Unbound+mod:  "
            << report["devices"]["unbound_with_candidate_module"].get<std::size_t>() << "\n";
    } else {
        out << "  Status:       " << report["devices"]["status"].get<std::string>() << "\n";
        if (report["devices"].contains("error")) {
            out << "  Error:        " << report["devices"]["error"].get<std::string>() << "\n";
        }
    }

    if (!report["update_providers"].empty()) {
        out << "\nUpdate Providers:\n";
        for (const auto& pj : report["update_providers"]) {
            out << "  " << pj["id"].get<std::string>() << ": " << pj["state"].get<std::string>();
            if (pj.contains("reason")) out << " (" << pj["reason"].get<std::string>() << ")";
            out << "\n";
        }
    }

    out << "\nFindings:\n";
    if (issues.empty()) {
        out << "  (no issues detected)\n";
    } else {
        for (const auto& issue : issues) out << "  - " << issue << "\n";
    }
    return localFailure ? kFailed : kOk;
}

std::string currentUtcIso8601() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &now) != 0) return {};
#else
    if (gmtime_r(&now, &utc) == nullptr) return {};
#endif
    std::array<char, 32> buf{};
    if (std::strftime(buf.data(), buf.size(), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) return {};
    return {buf.data()};
}

std::string currentObservationId() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &now) != 0) return "hw-unknown";
#else
    if (gmtime_r(&now, &utc) == nullptr) return "hw-unknown";
#endif
    std::array<char, 32> buf{};
    if (std::strftime(buf.data(), buf.size(), "hw-%Y%m%d-%H%M%S", &utc) == 0) return "hw-unknown";
    return {buf.data()};
}

std::string readLinuxBootId() {
#ifndef _WIN32
    std::ifstream in("/proc/sys/kernel/random/boot_id");
    std::string line;
    if (std::getline(in, line)) return line;
#endif
    return {};
}

std::filesystem::path defaultHistoryStoreDir() {
    if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        return std::filesystem::path(xdg) / "devmgr" / "hardware-history";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".local" / "state" / "devmgr" / "hardware-history";
    }
    return std::filesystem::temp_directory_path() / "devmgr-hardware-history";
}

// A08: Focused read-only driver audit across present devices.
int doDevicesDrivers(const Context& context, const std::vector<std::string>& rest,
                     std::ostream& out, std::ostream& err) {
    bool json = false;
    bool issuesOnly = false;
    for (const auto& a : rest) {
        if (a == "--json") {
            json = true;
        } else if (a == "--issues-only") {
            issuesOnly = true;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return kUsage;
        }
    }
    auto devices = context.enumerator.enumerate();
    if (!devices) return reportEnumerationFailure(err, devices.error());

    auto arr = nlohmann::ordered_json::array();
    std::size_t shown = 0;
    for (const auto& d : *devices) {
        const auto badge = core::judgeDriverBadge(d, d.status == core::DeviceStatus::Disabled
                                                         ? core::DisabledLookupState::Disabled
                                                         : core::DisabledLookupState::NotDisabled);
        const bool hasIssue = d.problem.has_value() || d.status == core::DeviceStatus::Error ||
                              badge == core::DriverDiagnosticBadge::NotBoundModuleAvailable ||
                              badge == core::DriverDiagnosticBadge::NoDriverInKernel;
        if (issuesOnly && !hasIssue) continue;

        const std::string state = [&] {
            if (d.problem) return std::string("problem");
            if (d.status == core::DeviceStatus::Disabled) return std::string("disabled");
            if (d.boundDriver && !d.boundDriver->empty()) return std::string("bound");
            if (badge == core::DriverDiagnosticBadge::NotBoundModuleAvailable)
                return std::string("unbound-module-available");
            if (badge == core::DriverDiagnosticBadge::NoDriverInKernel)
                return std::string("unbound-no-driver");
            return std::string("unbound-expected");
        }();
        ++shown;
        if (json) {
            nlohmann::ordered_json row{{"id", d.id.value},
                                       {"name", core::displayDeviceName(d)},
                                       {"bus", core::to_string(d.bus)},
                                       {"driver_state", state}};
            if (d.boundDriver && !d.boundDriver->empty()) row["bound_driver"] = *d.boundDriver;
            if (d.aliasModules && !d.aliasModules->empty())
                row["candidate_modules"] = *d.aliasModules;
            if (d.problem) row["problem"] = d.problem->summary;
            arr.push_back(std::move(row));
        } else {
            out << d.id.value << "  [" << state << "]  " << core::displayDeviceName(d);
            if (d.boundDriver && !d.boundDriver->empty()) {
                out << "  driver=" << *d.boundDriver;
            } else if (d.aliasModules && !d.aliasModules->empty()) {
                out << "  candidates=";
                for (std::size_t i = 0; i < d.aliasModules->size(); ++i) {
                    if (i > 0) out << ",";
                    out << (*d.aliasModules)[i];
                }
            }
            if (d.problem) out << "  (" << d.problem->summary << ")";
            out << "\n";
        }
    }
    if (json) {
        out << arr.dump(2) << "\n";
    } else if (shown == 0) {
        out << (issuesOnly ? "(no driver issues detected)\n" : "(no devices)\n");
    }
    return kOk;
}

// A02: Offline redacted diagnostic report (Markdown or JSON).
int doReport(const Context& context, const std::vector<std::string>& rest, std::ostream& out,
             std::ostream& err) {
    std::string format = "markdown";
    std::optional<std::string> outputPath;
    bool redact = true;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if (a == "--format") {
            if (i + 1 >= rest.size()) {
                err << "devmgr: --format needs markdown|json\n";
                return kUsage;
            }
            format = rest[++i];
            if (format != "markdown" && format != "json") {
                err << "devmgr: unknown report format '" << format << "' (want markdown|json)\n";
                return kUsage;
            }
        } else if (a == "--output" || a == "-o") {
            if (i + 1 >= rest.size()) {
                err << "devmgr: --output needs a file path\n";
                return kUsage;
            }
            outputPath = rest[++i];
        } else if (a == "--no-redact") {
            redact = false;
        } else {
            err << "devmgr: unexpected argument '" << a << "'\n";
            return kUsage;
        }
    }

    core::DiagnosticReportInput input;
    input.appVersion = core::versionLine("devmgr");
    input.generatedAtUtc = currentUtcIso8601();
    if (context.capabilities.systemInfo) {
        if (auto info = context.systemInfo.query()) {
            input.system = core::DiagnosticReportSystem{.osVersion = info->osVersion,
                                                        .kernelVersion = info->kernelVersion,
                                                        .secureBoot = info->secureBoot,
                                                        .lockdownMode = info->lockdownMode,
                                                        .rebootPending = info->rebootPending};
        }
    }
    if (context.capabilities.deviceEnumeration) {
        if (auto devices = context.enumerator.enumerate()) {
            input.devices = std::move(*devices);
        } else {
            return reportEnumerationFailure(err, devices.error());
        }
    }
    if (context.capabilities.driverManagement) {
        if (auto mods = context.drivers.listLoadedModules()) input.modules = std::move(*mods);
    }
    for (pal::IUpdateProvider* provider : context.updateProviders) {
        if (provider == nullptr) continue;
        const auto avail = provider->availability();
        std::size_t count = 0;
        if (avail.available) {
            if (auto cands = provider->enumerate()) count = cands->size();
        }
        input.updateProviders.push_back(
            core::DiagnosticReportProvider{.id = provider->providerId(),
                                           .available = avail.available,
                                           .version = avail.version,
                                           .reason = avail.error ? avail.error->message : "",
                                           .candidateCount = count});
    }

    const auto prepared = core::prepareDiagnosticReport(input, {.redactSensitive = redact});
    const std::string rendered = format == "json"
                                     ? core::renderDiagnosticReportJson(prepared, redact) + "\n"
                                     : core::renderDiagnosticReportMarkdown(prepared, redact);

    if (outputPath) {
        std::ofstream file(*outputPath, std::ios::binary | std::ios::trunc);
        if (!file) {
            err << "devmgr: cannot write report to '" << *outputPath << "'\n";
            return kFailed;
        }
        file << rendered;
        if (!file) {
            err << "devmgr: write failed for '" << *outputPath << "'\n";
            return kFailed;
        }
        out << "Report written to " << *outputPath
            << (redact ? " (redacted)\n" : " (unredacted)\n");
        return kOk;
    }
    out << rendered;
    return kOk;
}

// A03: Cross-boot hardware history (capture | list | diff).
int runHistory(const Context& context, const std::vector<std::string>& args, std::ostream& out,
               std::ostream& err) {
    if (args.empty()) {
        err << "devmgr: history needs a command (capture|list|diff)\n";
        return kUsage;
    }
    const std::string& verb = args.front();
    std::filesystem::path storeDir = defaultHistoryStoreDir();
    bool json = false;
    std::vector<std::string> pos;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--json") {
            json = true;
        } else if (args[i] == "--store") {
            if (i + 1 >= args.size()) {
                err << "devmgr: --store needs a directory path\n";
                return kUsage;
            }
            storeDir = args[++i];
        } else if (args[i].starts_with("--")) {
            err << "devmgr: unexpected argument '" << args[i] << "'\n";
            return kUsage;
        } else {
            pos.push_back(args[i]);
        }
    }

    auto captureLive = [&](std::string obsId) -> core::Result<core::HardwareObservation> {
        if (!context.capabilities.deviceEnumeration) {
            return core::makeError(core::Error::Code::Unsupported,
                                   "device enumeration is not available on this platform");
        }
        auto devices = context.enumerator.enumerate();
        if (!devices) return tl::unexpected(devices.error());
        std::string osVer;
        std::string kernVer;
        if (context.capabilities.systemInfo) {
            if (auto info = context.systemInfo.query()) {
                osVer = info->osVersion;
                kernVer = info->kernelVersion;
            }
        }
        std::size_t modCount = 0;
        if (context.capabilities.driverManagement) {
            if (auto mods = context.drivers.listLoadedModules()) modCount = mods->size();
        }
        return core::buildHardwareObservation(std::move(obsId), currentUtcIso8601(),
                                              readLinuxBootId(), std::move(osVer),
                                              std::move(kernVer), *devices, modCount);
    };

    if (verb == "capture") {
        if (!pos.empty()) {
            err << "devmgr: unexpected argument '" << pos.front() << "'\n";
            return kUsage;
        }
        auto obs = captureLive(currentObservationId());
        if (!obs) return reportError(err, obs.error());
        auto saved = core::saveHardwareObservation(storeDir, *obs);
        if (!saved) return reportError(err, saved.error());
        if (json) {
            out << core::hardwareObservationToJson(*obs) << "\n";
        } else {
            out << obs->id << "  (" << obs->devices.size() << " devices, kernel "
                << (obs->kernelVersion.empty() ? "unknown" : obs->kernelVersion) << ")\n";
        }
        return kOk;
    }

    if (verb == "list") {
        if (!pos.empty()) {
            err << "devmgr: unexpected argument '" << pos.front() << "'\n";
            return kUsage;
        }
        auto all = core::listHardwareObservations(storeDir);
        if (!all) return reportError(err, all.error());
        if (json) {
            auto arr = nlohmann::ordered_json::array();
            for (const auto& o : *all) {
                arr.push_back(nlohmann::ordered_json{{"id", o.id},
                                                     {"captured_at_utc", o.capturedAtUtc},
                                                     {"boot_id", o.bootId},
                                                     {"kernel_version", o.kernelVersion},
                                                     {"device_count", o.devices.size()}});
            }
            out << arr.dump(2) << "\n";
            return kOk;
        }
        if (all->empty()) {
            out << "(no hardware observations captured yet)\n";
            return kOk;
        }
        for (const auto& o : *all) {
            out << o.id << "  " << o.capturedAtUtc << "  kernel=" << o.kernelVersion
                << "  devices=" << o.devices.size() << "\n";
        }
        return kOk;
    }

    if (verb == "diff") {
        if (pos.size() > 2) {
            err << "usage: devmgr history diff [<older> [<newer>]] [--store <dir>] [--json]\n";
            return kUsage;
        }
        auto all = core::listHardwareObservations(storeDir);
        if (!all) return reportError(err, all.error());
        if (all->empty()) {
            err << "devmgr: no hardware observations in " << storeDir.string() << "\n";
            return kNotFound;
        }
        auto findByPrefix =
            [&](const std::string& prefix) -> std::optional<core::HardwareObservation> {
            std::vector<const core::HardwareObservation*> hits;
            for (const auto& o : *all) {
                if (o.id.starts_with(prefix)) hits.push_back(&o);
            }
            if (hits.size() == 1) return *hits.front();
            return std::nullopt;
        };

        core::HardwareObservation older;
        if (pos.empty()) {
            older = all->back();
        } else {
            auto found = findByPrefix(pos[0]);
            if (!found) {
                err << "devmgr: no unique observation matches '" << pos[0] << "'\n";
                return kNotFound;
            }
            older = std::move(*found);
        }

        core::HardwareObservation newer;
        if (pos.size() == 2) {
            auto found = findByPrefix(pos[1]);
            if (!found) {
                err << "devmgr: no unique observation matches '" << pos[1] << "'\n";
                return kNotFound;
            }
            newer = std::move(*found);
        } else {
            auto live = captureLive("live");
            if (!live) return reportError(err, live.error());
            newer = std::move(*live);
        }

        const auto diff = core::diffHardwareObservations(older, newer);
        if (json) {
            out << core::hardwareDiffToJson(diff) << "\n";
        } else {
            out << core::formatHardwareDiffText(diff);
        }
        return kOk;
    }

    err << "devmgr: unknown history command '" << verb << "' (want capture|list|diff)\n";
    return kUsage;
}

// A12: Read-only kernel modules CLI (list | show).
int runModules(const Context& context, const std::vector<std::string>& args, std::ostream& out,
               std::ostream& err) {
    if (!context.capabilities.driverManagement) {
        err << "devmgr: kernel module inspection is not available on this platform\n";
        return kFailed;
    }
    if (args.empty()) {
        err << "devmgr: modules needs a command (list|show)\n";
        return kUsage;
    }
    const std::string& verb = args.front();
    const std::vector<std::string> rest(args.begin() + 1, args.end());

    if (verb == "list") {
        bool json = false;
        std::string filter;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (rest[i] == "--json") {
                json = true;
            } else if (rest[i] == "--filter") {
                if (i + 1 >= rest.size()) {
                    err << "devmgr: --filter needs a value\n";
                    return kUsage;
                }
                filter = rest[++i];
            } else {
                err << "devmgr: unexpected argument '" << rest[i] << "'\n";
                return kUsage;
            }
        }
        auto mods = context.drivers.listLoadedModules();
        if (!mods) return reportError(err, mods.error());
        std::string needle = filter;
        for (char& c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        auto arr = nlohmann::ordered_json::array();
        std::size_t shown = 0;
        for (const auto& m : *mods) {
            if (!needle.empty()) {
                std::string low = m.name;
                for (char& c : low)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (low.find(needle) == std::string::npos) continue;
            }
            ++shown;
            if (json) {
                arr.push_back(nlohmann::ordered_json{{"name", m.name},
                                                     {"size_bytes", m.sizeBytes},
                                                     {"ref_count", m.refCount},
                                                     {"holders", m.holders}});
            } else {
                out << m.name << "  size=" << m.sizeBytes << "  ref=" << m.refCount;
                if (!m.holders.empty()) {
                    out << "  used_by=";
                    for (std::size_t i = 0; i < m.holders.size(); ++i) {
                        if (i > 0) out << ",";
                        out << m.holders[i];
                    }
                }
                out << "\n";
            }
        }
        if (json) {
            out << arr.dump(2) << "\n";
        } else if (shown == 0) {
            out << "(no matching modules)\n";
        }
        return kOk;
    }

    if (verb == "show") {
        bool json = false;
        std::optional<std::string> name;
        for (const auto& a : rest) {
            if (a == "--json") {
                json = true;
            } else if (!name && !a.starts_with("--")) {
                name = a;
            } else {
                err << "devmgr: unexpected argument '" << a << "'\n";
                return kUsage;
            }
        }
        if (!name) {
            err << "devmgr: modules show needs a module name\n";
            return kUsage;
        }
        auto info = context.drivers.moduleInfo(*name);
        if (!info) return reportError(err, info.error());
        if (json) {
            nlohmann::ordered_json j{{"name", info->name},
                                     {"kind", core::to_string(info->kind)},
                                     {"version", info->version},
                                     {"path", info->path},
                                     {"loaded", info->loaded},
                                     {"is_signed", info->isSigned},
                                     {"dependencies", info->dependencies}};
            if (info->signer && !info->signer->empty()) j["signer"] = *info->signer;
            out << j.dump(2) << "\n";
        } else {
            out << "Name:        " << info->name << "\n";
            out << "Kind:        " << core::to_string(info->kind) << "\n";
            if (!info->version.empty()) out << "Version:     " << info->version << "\n";
            if (!info->path.empty()) out << "Path:        " << info->path << "\n";
            out << "Loaded:      " << (info->loaded ? "yes" : "no") << "\n";
            out << "Signed:      " << (info->isSigned ? "yes" : "no") << "\n";
            if (info->signer && !info->signer->empty())
                out << "Signer:      " << *info->signer << "\n";
            if (!info->dependencies.empty()) {
                out << "Depends:     ";
                for (std::size_t i = 0; i < info->dependencies.size(); ++i) {
                    if (i > 0) out << ", ";
                    out << info->dependencies[i];
                }
                out << "\n";
            }
        }
        return kOk;
    }

    err << "devmgr: unknown modules command '" << verb << "' (want list|show)\n";
    return kUsage;
}

// A12: Read-only updates / firmware / DKMS CLI (list).
int runUpdates(const Context& context, const std::vector<std::string>& args, std::ostream& out,
               std::ostream& err) {
    if (args.empty() || args.front() != "list") {
        err << "devmgr: updates needs 'list [--json]'\n";
        return kUsage;
    }
    bool json = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--json") {
            json = true;
        } else {
            err << "devmgr: unexpected argument '" << args[i] << "'\n";
            return kUsage;
        }
    }
    if (context.updateProviders.empty()) {
        if (json) {
            out << "[]\n";
        } else {
            out << "(no update providers available on this platform)\n";
        }
        return kOk;
    }
    auto root = nlohmann::ordered_json::array();
    for (pal::IUpdateProvider* provider : context.updateProviders) {
        if (provider == nullptr) continue;
        const auto avail = provider->availability();
        nlohmann::ordered_json pj{{"provider", provider->providerId()},
                                  {"available", avail.available}};
        if (avail.version && !avail.version->empty()) pj["version"] = *avail.version;
        if (avail.error && !avail.error->message.empty()) pj["error"] = avail.error->message;
        auto candsJson = nlohmann::ordered_json::array();
        if (avail.available) {
            if (auto cands = provider->enumerate()) {
                for (const auto& c : *cands) {
                    nlohmann::ordered_json cj{{"id", c.id},
                                              {"name", c.displayName},
                                              {"current_version", c.currentVersion}};
                    if (c.candidateVersion) cj["candidate_version"] = *c.candidateVersion;
                    candsJson.push_back(std::move(cj));
                }
            }
        }
        pj["candidates"] = std::move(candsJson);
        root.push_back(std::move(pj));
    }
    if (json) {
        out << root.dump(2) << "\n";
        return kOk;
    }
    for (const auto& pj : root) {
        out << "[" << pj["provider"].get<std::string>() << "] "
            << (pj["available"].get<bool>() ? "available" : "unavailable");
        if (pj.contains("error")) out << " (" << pj["error"].get<std::string>() << ")";
        out << "\n";
        for (const auto& c : pj["candidates"]) {
            out << "  " << c["name"].get<std::string>() << "  "
                << c["current_version"].get<std::string>();
            if (c.contains("candidate_version")) {
                out << " -> " << c["candidate_version"].get<std::string>();
            }
            out << "\n";
        }
    }
    return kOk;
}

int runDevices(const Context& context, const std::vector<std::string>& args, std::ostream& out,
               std::ostream& err) {
    if (args.empty()) {
        err << (context.capabilities.kernelLog
                    ? "devmgr: devices needs a command (list|show|drivers|log)\n"
                    : "devmgr: devices needs a command (list|show|drivers)\n");
        return kUsage;
    }
    const std::string& verb = args.front();
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    if (verb == "list") return doDevicesList(context.enumerator, rest, out, err);
    if (verb == "show") return doDevicesShow(context.enumerator, rest, out, err);
    if (verb == "drivers") return doDevicesDrivers(context, rest, out, err);
    if (verb == "log") return doDevicesLog(context, rest, out, err);
    err << "devmgr: unknown devices command '" << verb << "'\n";
    return kUsage;
}

// NOLINTEND(bugprone-easily-swappable-parameters)

}  // namespace

int runSnapshot(pal::IPrivilegedChannel& channel, const std::vector<std::string>& args,
                std::ostream& out, std::ostream& err) {
    if (args.empty()) return usage(err);
    const std::string& verb = args.front();
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    if (verb == "list") return doList(channel, rest, out, err);
    if (verb == "history") return doHistory(channel, rest, out, err);
    if (verb == "create") return doCreate(channel, rest, out, err);
    if (verb == "diff") return doDiff(channel, rest, out, err);
    if (verb == "restore") return doRestore(channel, rest, out, err);
    if (verb == "delete") return doDelete(channel, rest, out, err);
    err << "devmgr: unknown snapshot command '" << verb << "'\n";
    return usage(err);
}

int run(const Context& context, const std::vector<std::string>& args, std::ostream& out,
        std::ostream& err) {
    // Read once, from the descriptor: whether this platform offers the
    // inventory family at all is a build-and-machine fact, not something to
    // discover by calling the enumerator and failing (design D1).
    const bool inventory = context.capabilities.deviceEnumeration;
    const bool kernelLog = context.capabilities.kernelLog;
    if (args.empty()) return topLevelUsage(err, inventory, kernelLog);
    const std::string& family = args.front();
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    // `snapshot` reaches the channel; `devices list`/`show` never do (`devices
    // log` falls back to the channel only on Permission). Nothing above this
    // line has touched any backend, so the no-args, unknown-family and usage
    // paths make no connection attempt of any kind (task 6.2).
    if (family == "snapshot") return runSnapshot(context.channel, rest, out, err);
    if (family == "doctor") return doDoctor(context, rest, out, err);
    if (family == "report") return doReport(context, rest, out, err);
    if (family == "history") return runHistory(context, rest, out, err);
    if (family == "modules") return runModules(context, rest, out, err);
    if (family == "updates") return runUpdates(context, rest, out, err);
    if (family == "devices" && inventory) return runDevices(context, rest, out, err);
    if (family == "devices") {
        // The platform has no enumerator, so this verb cannot exist here. Said
        // once, calmly, with no instruction to act on — there is nothing the
        // user can install or start that would change it.
        err << "devmgr: device inventory is not available on this platform\n";
        return topLevelUsage(err, /*inventoryOffered=*/false, /*kernelLogOffered=*/false);
    }
    return topLevelUsage(err, inventory, kernelLog);
}

int run(pal::IPrivilegedChannel& channel, const std::vector<std::string>& args, std::ostream& out,
        std::ostream& err) {
    const Context context{
        .channel = channel, .enumerator = pal::refusingDeviceEnumerator(), .capabilities = {}};
    return run(context, args, out, err);
}

}  // namespace devmgr::cli
