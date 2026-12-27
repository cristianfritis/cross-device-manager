"""Assertions over captured surfaces.

Two rules govern everything here.

D5 -- assert COMPLETENESS, never absence of clipping. A clipped row and a row
that fits exactly are indistinguishable from the screen alone; the first attempt
at fixing F5 built a clipping detector and it immediately failed the healthy
80-column Snapshots legend, which fits exactly. So the legend check does not ask
"was this cut?", it asks "is every shortcut the widest render advertises still
here?" -- which the design's own stated degradation order makes decidable:
the legend gives up typography, never a shortcut.

D10 -- on screen means SHOWING. Tree membership is never evidence of visibility.
"""
from __future__ import annotations

import json
import os
import re
import sys

TABS = ["Devices", "Modules", "Updates", "Snapshots"]
LEGEND_TOKEN = re.compile(r"(?:(?<=[\s(])|^)([A-Za-z?/]{1,12})=([A-Za-z/-]+)")


class Failures(list):
    def add(self, check, detail):
        self.append({"check": check, "detail": detail})


# ---------------------------------------------------------------- helpers
def showing(node):
    """Every on-screen claim goes through here (D10)."""
    out = []
    if node.get("showing"):
        out.append(node)
    for c in node["children"]:
        out.extend(showing(c))
    return out


def find_role(node, role):
    if node["role"] == role:
        return node
    for c in node["children"]:
        r = find_role(c, role)
        if r:
            return r
    return None


def all_text(node):
    return " ".join(n["name"] for n in showing(node) if n["name"])


def legend_keys(pane_text):
    """The set of shortcut keys the legend advertises, from the real pane."""
    for line in reversed(pane_text.splitlines()):
        if line.count("=") >= 2:
            return {k for k, _ in LEGEND_TOKEN.findall(line)}, line.strip()
    return set(), ""


def load(path):
    with open(path) as fh:
        return json.load(fh)


# ---------------------------------------------------------------- checks
def check_accessible_names(gui_dir, fails):
    """docs/DESIGN.md 10.1: every focusable list, tree and filter carries an
    accessible name; toolbar actions carry their visible text as their name."""
    for tab in TABS:
        p = f"{gui_dir}/gui-{tab}.json"
        if not os.path.exists(p):
            continue
        tree = load(p)
        for n in showing(tree):
            needs_name = (
                n["role"] in {"list", "tree", "table", "text", "push button"}
                and n["focusable"]
            ) or n["role"] == "push button"
            if needs_name and not n["name"].strip():
                fails.add("accessible-name",
                          f"{tab}: showing {n['role']} has no accessible name")


def check_hidden_is_not_showing(gui_dir, fails):
    """tab-contextual-toolbar: an off-tab verb is hidden, not merely disabled.

    Only decidable because we filter on showing state -- the actions stay in the
    tree either way (D10)."""
    owner = {
        "Refresh": "Devices", "Disable": "Devices", "Enable": "Devices",
        "Bind driver…": "Devices", "Unbind driver (advanced)": "Devices",
        "Load Module…": "Modules", "Unload": "Modules",
        "Refresh Updates": "Updates", "Install Update": "Updates",
        "Dismiss Request": "Updates",
        "Create Snapshot…": "Snapshots", "Restore Snapshot…": "Snapshots",
        "Diff Snapshot": "Snapshots", "History": "Snapshots",
        "Delete Snapshot": "Snapshots",
    }
    for tab in TABS:
        p = f"{gui_dir}/gui-{tab}.json"
        if not os.path.exists(p):
            continue
        tree = load(p)
        bar = find_role(tree, "tool bar")
        if bar is None:
            fails.add("toolbar", f"{tab}: no toolbar in the tree")
            continue
        vis = {c["name"] for c in bar["children"]
               if c.get("showing") and c["name"].strip()}
        for name in vis:
            if owner.get(name) not in (None, tab):
                fails.add("off-tab-verb",
                          f"{tab}: '{name}' belongs to {owner[name]} but is showing")


def check_no_clipped_controls(gui_dir, fails, width, height):
    """10.1: primary controls (toolbar, full-width banner, filter/view bar,
    lists, and detail trees) can never be squeezed off-screen."""
    primary_roles = {"push button", "toggle button", "combo box", "text", "list", "tree", "table"}
    for tab in TABS:
        p = f"{gui_dir}/gui-{tab}.json"
        if not os.path.exists(p):
            continue
        tree = load(p)
        frame = find_role(tree, "frame")
        if frame is None or not frame["extents"]:
            continue
        fx, fy, fw, fh = frame["extents"]
        for n in showing(tree):
            if not n.get("extents"):
                continue
            is_banner = n["role"] == "label" and "unavailable" in n["name"]
            if n["role"] not in primary_roles and not is_banner:
                continue
            if n["role"] == "push button" and not n["name"].strip():
                continue
            x, y, w, h = n["extents"]
            if w <= 0 or h <= 0:
                continue
            if x < fx or y < fy or x + w > fx + fw or y + h > fy + fh:
                fails.add("clipped-control",
                          f"{tab}@{width}x{height}: {n['role']} '{n['name']}' extends outside "
                          f"the window ({x},{y},{w},{h} vs {fx},{fy},{fw},{fh})")


def check_legend_completeness(tui_root, sizes, fails):
    """F3. The design degrades the legend by giving up typography, NEVER a
    shortcut -- so the set of advertised keys must be identical at every width.
    At 80x24 the degraded Snapshots legend used to lose q=quit entirely."""
    for tab in TABS:
        widest = None
        for (w, h) in sizes:
            p = f"{tui_root}/{w}x{h}/tui-{tab}.txt"
            if not os.path.exists(p):
                continue
            keys, line = legend_keys(open(p).read())
            if not keys:
                continue
            if widest is None:
                widest = (w, h, keys, line)
                continue
            missing = widest[2] - keys
            if missing:
                fails.add("legend-completeness",
                          f"{tab}: keys {sorted(missing)} present at "
                          f"{widest[0]}x{widest[1]} but absent at {w}x{h} -- "
                          f"got '{line}'")


def check_quit_always_discoverable(tui_root, sizes, fails):
    """10: the TUI always provides a discoverable way to quit."""
    for tab in TABS:
        for (w, h) in sizes:
            p = f"{tui_root}/{w}x{h}/tui-{tab}.txt"
            if not os.path.exists(p):
                continue
            keys, line = legend_keys(open(p).read())
            if keys and "q" not in keys:
                fails.add("quit-discoverable",
                          f"{tab}@{w}x{h}: no q= shortcut in legend '{line}'")


def check_color_independence(tui_root, sizes, fails):
    """10: never communicate state by colour alone. capture-pane strips SGR, so
    the coloured and NO_COLOR renders must carry byte-identical text across
    every row including the focused row, in both Unicode and Ascii glyph tiers."""
    for tab in TABS:
        for (w, h) in sizes:
            for tier_label, tier_suffix in (("unicode", ""), ("ascii", "-ascii")):
                a = f"{tui_root}/{w}x{h}/tui-{tab}{tier_suffix}.txt"
                b = f"{tui_root}/{w}x{h}/tui-{tab}{tier_suffix}-nocolor.txt"
                if not (os.path.exists(a) and os.path.exists(b)):
                    continue
                if open(a).read().splitlines() != open(b).read().splitlines():
                    fails.add("color-independence",
                              f"{tab}@{w}x{h} ({tier_label}): text differs between coloured "
                              f"and NO_COLOR renders")


def check_tui_ascii_tier(tui_root, sizes, fails):
    """Verify Ascii glyph tier emits pure ASCII UI chrome without box drawing."""
    box_chars = set("─│┃╭╮╰╯├┤┌┐└┘·—…")
    for tab in TABS:
        for (w, h) in sizes:
            p = f"{tui_root}/{w}x{h}/tui-{tab}-ascii.txt"
            if not os.path.exists(p):
                continue
            text = open(p).read()
            bad = sorted({ch for ch in text if ch in box_chars})
            if bad:
                fails.add("ascii-chrome",
                          f"{tab}@{w}x{h} (ascii): non-ASCII UI chrome leaked: {bad}")


def check_tui_long_value_recovery(tui_root, sizes, fails):
    """Verify the fixture's 86-char device name is recoverable in full in the
    TUI detail pane at 120x32, 100x28, and 80x24 via wrapping + scrolling."""
    full_tokens = [
        "Fixture", "Extremely", "Long", "Device", "Name", "For", "Elision",
        "Testing", "Across", "Both", "Surfaces", "0123456789",
    ]
    for (w, h) in sizes:
        p = f"{tui_root}/{w}x{h}/tui-Devices-longrow.txt"
        if not os.path.exists(p):
            fails.add("tui-long-value-detail",
                      f"TUI@{w}x{h}: long-row detail recovery capture missing ({p})")
            continue
        raw = open(p).read()
        # Extract right-hand detail pane interior across all captured scroll frames
        # and collapse line breaks so wrapped words/tokens reconstruct cleanly.
        detail_chunks = []
        for ln in raw.splitlines():
            bars = [idx for idx, ch in enumerate(ln) if ch == "│"]
            if len(bars) >= 2:
                detail_chunks.append(ln[bars[-2] + 1:bars[-1]].strip(" ┃"))
        joined_space = " ".join(c for c in detail_chunks if c)
        joined_compact = "".join(detail_chunks)
        missing = [t for t in full_tokens if t not in joined_space and t not in joined_compact]
        if missing:
            fails.add("tui-long-value-detail",
                      f"TUI@{w}x{h}: long fixture device name not fully recovered in detail pane "
                      f"(missing tokens: {missing})")


def check_tui_resize_recovery(tui_root, fails):
    """Verify sub-minimum (<80x24) degradation and clean recovery to 80x24."""
    sub = f"{tui_root}/tui-submin.txt"
    rec = f"{tui_root}/tui-recovered.txt"
    if not (os.path.exists(sub) and os.path.exists(rec)):
        return
    sub_text = open(sub).read()
    rec_text = open(rec).read()
    if "80x24" not in sub_text and "too small" not in sub_text.lower():
        fails.add("resize-recovery", "sub-minimum capture did not render minimum-size notice")
    if "q=quit)" not in rec_text or "Devices" not in rec_text:
        fails.add("resize-recovery", "resize back to 80x24 did not restore full Devices UI")


def check_cross_surface_parity(gui_dir, tui_dir, fails):
    """9 / F1. The availability sentence is taken from whichever surface renders
    it -- never authored here -- and must appear on the other one too."""
    for tab in TABS:
        tp = f"{tui_dir}/tui-{tab}.txt"
        gp = f"{gui_dir}/gui-{tab}.json"
        if not (os.path.exists(tp) and os.path.exists(gp)):
            continue
        tui_text = open(tp).read()
        sentence = None
        for line in tui_text.splitlines():
            if "unavailable" in line:
                sentence = line.strip().lstrip("?◌").strip()
                break
        if not sentence:
            continue
        core = sentence.split("—")[0].split("--")[0].strip()
        if len(core) < 8:
            continue
        gui_text = all_text(load(gp))
        if core not in " ".join(gui_text.split()):
            fails.add("cross-surface-parity",
                      f"{tab}: TUI shows '{core}' but it is nowhere on the GUI surface")


def _parent_of(root, target):
    stack = [root]
    while stack:
        n = stack.pop()
        for c in n["children"]:
            if c is target:
                return n
            stack.append(c)
    return None


def check_severity_role(gui_dir, fails):
    """F2. A shared sentence keeps the severity role its accessor carries: the
    glyph, and a route to the diagnostic.

    Both halves are checked STRUCTURALLY. An earlier version of this check
    asserted a control literally named "Details" and produced four false
    failures -- the visual label is "Details", but the accessible name is
    "Backend diagnostics". Authoring an expected string here is precisely what
    D5 forbids, and the harness caught its own violation.
    """
    for tab in TABS:
        p = f"{gui_dir}/gui-{tab}.json"
        if not os.path.exists(p):
            continue
        tree = load(p)
        banner = None
        for n in showing(tree):
            if n["role"] == "label" and "unavailable" in n["name"]:
                banner = n
                break
        if banner is None:
            continue

        # The sentence must not arrive as a bare string: it carries a leading
        # severity glyph from its accessor.
        if banner["name"][:1].isalnum():
            fails.add("severity-role",
                      f"{tab}: availability sentence starts with no severity glyph "
                      f"-- {banner['name'][:40]!r}")

        # There must be a route to the diagnostic beside it. Identified by role
        # and focusability, never by an authored label.
        parent = _parent_of(tree, banner)
        siblings = parent["children"] if parent else []
        route = [s for s in siblings
                 if s is not banner and s.get("showing") and s["name"].strip()
                 and s["role"] in {"check box", "push button", "toggle button", "link"}]
        if not route:
            fails.add("severity-role",
                      f"{tab}: availability sentence shows with no adjacent control "
                      f"routing to its diagnostic")


def check_long_value_reachable_in_detail(gui_dir, fails):
    """docs/DESIGN.md 10.1: list rows elide long values (ElideRight, no wrap);
    the full value is always reachable in the detail pane.

    The expected value is the fixture's own device name -- input the harness
    fed the backend, not app-authored wording -- so this stays within D5.
    Before the umockdev fixture (task 3.5) this was unverifiable: whether any
    device name was long enough to elide depended on the host's hardware.
    """
    p = f"{gui_dir}/gui-Devices-longrow.json"
    if not os.path.exists(p):
        fails.add("long-value-detail",
                  "the fixture's long-named row was never selected -- "
                  "elision could not be checked")
        return
    tree = load(p)
    text = " ".join(all_text(tree).split())
    full = ("Fixture Extremely Long Device Name For Elision Testing "
            "Across Both Surfaces 0123456789")
    if full not in text:
        fails.add("long-value-detail",
                  "the long device name is elided in the list but is not present "
                  "in full anywhere on the surface (10.1)")


def check_devices_reach_both_surfaces(gui_dir, tui_dir, fails):
    """9: visible nouns match between surfaces. With a fixed device set the
    comparison is meaningful -- on a host device list it would differ per
    machine and could never be asserted."""
    tp = f"{tui_dir}/tui-Devices.txt"
    gp = f"{gui_dir}/gui-Devices.json"
    if not (os.path.exists(tp) and os.path.exists(gp)):
        return
    tui_text = " ".join(open(tp).read().split())
    gui_text = " ".join(all_text(load(gp)).split())
    # A short, stable prefix of each fixture row: long names elide on both
    # surfaces, so the whole string is not expected in a list row.
    for probe in ("Fixture Root Hub", "Fixture Deeply Nested",
                  "Fixture Deauthorized", "Fixture Display Controller"):
        on_gui = probe in gui_text
        on_tui = probe in tui_text
        if on_gui != on_tui:
            where = "GUI" if on_gui else "TUI"
            fails.add("device-parity",
                      f"'{probe}' is on the {where} Devices surface but not the other")


def _find_showing_by_role_and_name(node, role, name):
    for n in showing(node):
        if n["role"] == role and n["name"] == name:
            return n
    return None


def _tree_contains_role_and_name(node, role, name):
    if node["role"] == role and node["name"] == name:
        return True
    return any(_tree_contains_role_and_name(c, role, name) for c in node["children"])


def _find_showing_driver_view_combo(tree):
    """Locate the showing Devices view combo box in Driver state.

    Qt6 QAccessibleComboBox exposes currentText() as its AT-SPI name ('Driver'),
    while its popup list carries both 'Bus' and 'Driver' list items.
    """
    for n in showing(tree):
        if n["role"] != "combo box":
            continue
        if (_tree_contains_role_and_name(n, "list item", "Bus")
                and _tree_contains_role_and_name(n, "list item", "Driver")):
            if n["name"] in {"Driver", "Device view"}:
                return n
    return None


def _gui_devices_list_rows(tree):
    """Return ONLY showing list-item names from the Devices list widget.

    Excludes filter input and detail pane so text fragments elsewhere on screen
    can never count as a device-row match.
    """
    lst = _find_showing_by_role_and_name(tree, "list", "Devices")
    if lst is None:
        return None
    return [n["name"] for n in showing(lst) if n["role"] == "list item"]


def _strip_tui_row_prefix(cell):
    """Strip selection marker, status glyph, criticality badge, and leading space."""
    s = cell.strip()
    if s.startswith(">"):
        s = s[1:].lstrip()
    if s and s[0] in {"●", "○", "◌", "+", "-", "?"}:
        s = s[1:].lstrip()
    if s and s[0] in {"#", "~"}:
        s = s[1:].lstrip()
    return s


def _tui_left_pane_list_rows(pane_text):
    """Extract ONLY the visible device-list rows inside the TUI left pane.

    Bounded vertically between the filter separator and the bottom frame border,
    and horizontally inside the first vertical-bar column, so header, filter,
    detail pane, and status bar text can never satisfy a device-row check.
    """
    lines = pane_text.splitlines()
    in_list = False
    rows = []
    for ln in lines:
        if not ln:
            continue
        border_ch = ln[0]
        if not in_list:
            if border_ch == "├":
                in_list = True
                continue
            if border_ch in {"│", "+"}:
                end = ln.find(border_ch, 1)
                if end != -1:
                    inner = ln[1:end].strip()
                    if inner and set(inner) <= {"─", "-"}:
                        in_list = True
            continue
        if border_ch == "└":
            break
        if border_ch in {"│", "+"}:
            end = ln.find(border_ch, 1)
            if end == -1:
                continue
            cell = ln[1:end]
            stripped_cell = cell.strip()
            if border_ch == "+" and stripped_cell and set(stripped_cell) <= {"+", "-"}:
                break
            text = _strip_tui_row_prefix(cell)
            if text:
                rows.append(text)
    return rows


def _heading_name(row_text):
    """Extract group heading name from core::groupHeadingRow ('── <name> ──')."""
    s = row_text.strip()
    if s.startswith("── ") and s.endswith(" ──"):
        return s[3:-3].strip()
    return None


def _check_driver_rows(rows, surface_label, fails, require_full_parent=False):
    """Assert Driver-view group header, child row, parent context, and parent omission."""
    stripped = [r.strip() for r in rows]
    hdr_idx = None
    for idx, s in enumerate(stripped):
        if _heading_name(s) == "usbhid":
            hdr_idx = idx
            break
    if hdr_idx is None:
        fails.add("driver-view",
                  f"{surface_label}: '── usbhid ──' group header missing from Devices list rows")
        return False

    # Collect rows under '── usbhid ──' until the next group header.
    under_usbhid = []
    for s in stripped[hdr_idx + 1:]:
        if _heading_name(s) is not None:
            break
        under_usbhid.append(s)

    child_rows = [r for r in under_usbhid if r.startswith("Fixture HID")]
    if not child_rows:
        fails.add("driver-view",
                  f"{surface_label}: no visible child row starting with 'Fixture HID' under 'usbhid'")
        return False

    parent_token = "— Fixture Root" if require_full_parent else "— Fixture"
    if not any(parent_token in r for r in child_rows):
        fails.add("driver-view",
                  f"{surface_label}: visible 'Fixture HID' child row lacks Driver parent context "
                  f"('{parent_token}') -- got {child_rows[0]!r}")

    # Check parent omission BY DEVICE ROW (a row starting with the parent's name),
    # never by absence of the name echoed inside a child's Driver parent suffix.
    omitted_parent_rows = [s for s in stripped if s.startswith("Fixture Root Hub")]
    if omitted_parent_rows:
        fails.add("driver-view",
                  f"{surface_label}: eligible USB parent 'Fixture Root Hub' was not omitted "
                  f"as a device row -- got {omitted_parent_rows[0]!r}")
    return True


def check_driver_view(pdir, posture, fails):
    """Verify separate Driver-view captures across GUI and TUI pairs on one posture."""
    driver_pairs = [
        ((1024, 640), (120, 32)),
        ((1024, 640), (100, 28)),
        ((800, 520), (80, 24)),
    ]
    gui_checked = {}
    tui_checked = {}

    for (gw, gh) in {(g[0], g[1]) for g, _ in driver_pairs}:
        gpath = f"{pdir}/gui/{gw}x{gh}/gui-Devices-driver.json"
        label = f"{posture} GUI@{gw}x{gh} Driver"
        if not os.path.exists(gpath):
            fails.add("driver-view", f"{label}: capture file missing ({gpath})")
            gui_checked[(gw, gh)] = False
            continue
        tree = load(gpath)
        combo = _find_showing_driver_view_combo(tree)
        if combo is None:
            fails.add("driver-view", f"{label}: showing view combo box in Driver state missing")
            gui_checked[(gw, gh)] = False
            continue
        rows = _gui_devices_list_rows(tree)
        if rows is None:
            fails.add("driver-view", f"{label}: showing 'Devices' list widget missing")
            gui_checked[(gw, gh)] = False
            continue
        gui_checked[(gw, gh)] = _check_driver_rows(rows, label, fails, require_full_parent=True)

    for (tw, th) in {(t[0], t[1]) for _, t in driver_pairs}:
        col_path = f"{pdir}/tui/{tw}x{th}/tui-Devices-driver.txt"
        nc_path = f"{pdir}/tui/{tw}x{th}/tui-Devices-driver-nocolor.txt"
        pair_ok = True
        for variant, tpath in (("color", col_path), ("nocolor", nc_path)):
            label = f"{posture} TUI@{tw}x{th} ({variant}) Driver"
            if not os.path.exists(tpath):
                fails.add("driver-view", f"{label}: capture file missing ({tpath})")
                pair_ok = False
                continue
            pane = open(tpath).read()
            if "Devices · Driver view" not in pane:
                fails.add("driver-view", f"{label}: title does not show 'Devices · Driver view'")
                pair_ok = False
                continue
            keys, line = legend_keys(pane)
            for req in ("v", "q"):
                if req not in keys:
                    fails.add("driver-view",
                              f"{label}: legend missing '{req}=' shortcut -- got '{line}'")
            rows = _tui_left_pane_list_rows(pane)
            if not _check_driver_rows(rows, label, fails, require_full_parent=False):
                pair_ok = False
        if os.path.exists(col_path) and os.path.exists(nc_path):
            if open(col_path).read().splitlines() != open(nc_path).read().splitlines():
                fails.add("color-independence",
                          f"{posture} Devices-driver@{tw}x{th}: text differs between coloured "
                          f"and NO_COLOR renders")
        tui_checked[(tw, th)] = pair_ok

    for gsize, tsize in driver_pairs:
        if not (gui_checked.get(gsize) and tui_checked.get(tsize)):
            fails.add("driver-view-parity",
                      f"{posture}: Driver parity incomplete for GUI {gsize[0]}x{gsize[1]} "
                      f"vs TUI {tsize[0]}x{tsize[1]}")


def check_posture_actually_differs(root, fails):
    """The two postures must produce different surfaces.

    Without this, a fwupd double that failed to claim its name would leave the
    healthy posture looking exactly like the degraded one, and every check would
    still pass -- the sweep would report on a posture it never reached. The
    probes are fixture values the harness fed the backend, not app wording.
    """
    deg = f"{root}/degraded/tui/120x32/tui-Updates.txt"
    hea = f"{root}/healthy/tui/120x32/tui-Updates.txt"
    if not (os.path.exists(deg) and os.path.exists(hea)):
        return
    degraded_text = open(deg).read()
    healthy_text = open(hea).read()

    if "Fixture System Firmware" not in healthy_text:
        fails.add("posture-not-exercised",
                  "healthy posture does not show the seeded fwupd update -- "
                  "the fwupd double did not serve this run")
    if "Fixture System Firmware" in degraded_text:
        fails.add("posture-leak",
                  "degraded posture shows the seeded fwupd update -- a previous "
                  "posture's daemon leaked into this one")
    if degraded_text == healthy_text:
        fails.add("posture-not-exercised",
                  "degraded and healthy Updates surfaces are identical")


# ---------------------------------------------------------------- main
def main(root):
    fails = Failures()
    gui_sizes = [(1024, 640), (800, 520)]
    tui_sizes = [(120, 32), (100, 28), (80, 24)]

    for posture in sorted(os.listdir(root)):
        pdir = os.path.join(root, posture)
        if not os.path.isdir(pdir):
            continue
        fault = None
        for w, h in gui_sizes:
            gdir = f"{pdir}/gui/{w}x{h}"
            if os.path.exists(f"{gdir}/FAULT.json"):
                fault = load(f"{gdir}/FAULT.json")["harness_fault"]
                fails.add("HARNESS-FAULT", f"{posture}@{w}x{h}: {fault}")
                continue
            if not os.path.isdir(gdir):
                continue
            check_accessible_names(gdir, fails)
            check_hidden_is_not_showing(gdir, fails)
            check_no_clipped_controls(gdir, fails, w, h)
            check_severity_role(gdir, fails)
            check_long_value_reachable_in_detail(gdir, fails)
        troot = f"{pdir}/tui"
        if os.path.isdir(troot):
            check_legend_completeness(troot, tui_sizes, fails)
            check_quit_always_discoverable(troot, tui_sizes, fails)
            check_color_independence(troot, tui_sizes, fails)
            check_tui_ascii_tier(troot, tui_sizes, fails)
            check_tui_long_value_recovery(troot, tui_sizes, fails)
            check_tui_resize_recovery(troot, fails)
            for (gw, gh), (tw, th) in (((1024, 640), (120, 32)), ((800, 520), (80, 24))):
                if os.path.isdir(f"{pdir}/gui/{gw}x{gh}") and os.path.isdir(f"{troot}/{tw}x{th}"):
                    check_cross_surface_parity(f"{pdir}/gui/{gw}x{gh}",
                                               f"{troot}/{tw}x{th}", fails)
                    check_devices_reach_both_surfaces(f"{pdir}/gui/{gw}x{gh}",
                                                      f"{troot}/{tw}x{th}", fails)
        check_driver_view(pdir, posture, fails)

    check_posture_actually_differs(root, fails)

    json.dump(fails, open(f"{root}/failures.json", "w"), indent=2)
    if fails:
        print(f"\nDESIGN VERIFICATION: {len(fails)} failure(s)\n")
        for f in fails:
            print(f"  [{f['check']}] {f['detail']}")
        return 1
    print("\nDESIGN VERIFICATION: all checks passed\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
