"""Capture what a user would actually see, from the running binaries.

Nothing here reads a ViewModel, an offscreen widget, or a fixed-width
ftxui::Screen. The GUI is read through its AT-SPI tree; the TUI is read as bytes
out of a fixed-size tmux pane.

The one rule that matters (D10): an element's presence in the accessibility tree
says nothing about whether a user can see it. Qt leaves hidden QActions in the
tree with SHOWING=False, so every on-screen claim filters on that state. A
harness that asserted on tree membership would pass "this verb is hidden, not
merely disabled" no matter what the code did -- an assertion that cannot fail.
"""
from __future__ import annotations

import json
import os
import shlex
import subprocess
import sys
import time

TABS = ["Devices", "Modules", "Updates", "Snapshots"]
GUI_BIN = "/src/build/linux-debug/gui/devmgr-gui"
TUI_BIN = "/src/build/linux-debug/tui/devmgr-tui"


def launch(binary):
    """Prefix set by session.sh -- normally `umockdev-run -d <fixture> --`, so the
    app enumerates the fixture device set instead of the host's real one."""
    return shlex.split(os.environ.get("LAUNCH_PREFIX", "")) + [binary]


# --------------------------------------------------------------------------
# GUI
# --------------------------------------------------------------------------
def _pyatspi():
    import pyatspi  # imported late: only the GUI path needs a session bus
    return pyatspi


def _find_app(timeout=25):
    pyatspi = _pyatspi()
    deadline = time.time() + timeout
    while time.time() < deadline:
        desktop = pyatspi.Registry.getDesktop(0)
        for i in range(desktop.childCount):
            try:
                app = desktop.getChildAtIndex(i)
                if app and "devmgr-gui" in (app.name or ""):
                    return app
            except Exception:
                pass
        time.sleep(0.5)
    return None


def _node(acc, pyatspi):
    st = acc.getState()
    try:
        comp = acc.queryComponent()
        ext = comp.getExtents(pyatspi.DESKTOP_COORDS)
        extents = [ext.x, ext.y, ext.width, ext.height]
    except Exception:
        extents = None
    return {
        "name": acc.name or "",
        "role": acc.getRoleName(),
        "showing": st.contains(pyatspi.STATE_SHOWING),
        "visible": st.contains(pyatspi.STATE_VISIBLE),
        "enabled": st.contains(pyatspi.STATE_ENABLED),
        "focusable": st.contains(pyatspi.STATE_FOCUSABLE),
        "extents": extents,
        "children": [],
    }


def _walk(acc, pyatspi, depth=0):
    node = _node(acc, pyatspi)
    if depth < 12:
        for i in range(acc.childCount):
            try:
                node["children"].append(_walk(acc.getChildAtIndex(i), pyatspi, depth + 1))
            except Exception:
                pass
    return node


def _find_role(node, role):
    if node["role"] == role:
        return node
    for c in node["children"]:
        r = _find_role(c, role)
        if r:
            return r
    return None


def _find_acc(acc, role):
    if acc.getRoleName() == role:
        return acc
    for i in range(acc.childCount):
        try:
            r = _find_acc(acc.getChildAtIndex(i), role)
            if r:
                return r
        except Exception:
            pass
    return None


def _select_long_row(app, pyatspi, outdir):
    """Focus the fixture's long-named row and dump what the detail pane shows.

    The row is located by the fixture's own value -- data the harness supplies
    to the backend -- never by app-authored wording, so D5 still holds.
    """
    marker = "Fixture Extremely Long"
    lists = []

    def collect(acc):
        try:
            if acc.getRoleName() in {"list", "table", "tree"}:
                lists.append(acc)
            for i in range(acc.childCount):
                collect(acc.getChildAtIndex(i))
        except Exception:
            pass

    collect(app)
    for lst in lists:
        for i in range(lst.childCount):
            try:
                item = lst.getChildAtIndex(i)
                if marker not in (item.name or ""):
                    continue
                try:
                    item.queryComponent().grabFocus()
                except Exception:
                    pass
                try:
                    sel = lst.querySelection()
                    sel.selectChild(i)
                except Exception:
                    pass
                time.sleep(1.5)
                json.dump(_walk(app, pyatspi),
                          open(f"{outdir}/gui-Devices-longrow.json", "w"), indent=1)
                _shot(f"{outdir}/gui-Devices-longrow.png")
                return
            except Exception:
                pass


def _find_showing_acc(acc, pyatspi, role, name=None):
    try:
        st = acc.getState()
        if (acc.getRoleName() == role
                and st.contains(pyatspi.STATE_SHOWING)
                and (name is None or (acc.name or "") == name)):
            return acc
    except Exception:
        pass
    for i in range(acc.childCount):
        try:
            found = _find_showing_acc(acc.getChildAtIndex(i), pyatspi, role, name)
            if found is not None:
                return found
        except Exception:
            pass
    return None


def _find_item_with_parent(root, target_name):
    roles = {"list item", "menu item", "table cell"}
    for i in range(root.childCount):
        try:
            child = root.getChildAtIndex(i)
            if child.getRoleName() in roles and (child.name or "") == target_name:
                return root, i, child
            found = _find_item_with_parent(child, target_name)
            if found is not None:
                return found
        except Exception:
            pass
    return None


def _gui_devices_list_has_header(app, pyatspi, header):
    lst = _find_showing_acc(app, pyatspi, "list", "Devices")
    if lst is None:
        return False
    decorated = f"── {header} ──"
    for i in range(lst.childCount):
        try:
            item = lst.getChildAtIndex(i)
            text = (item.name or "").strip()
            if text in {header, decorated} and item.getState().contains(pyatspi.STATE_SHOWING):
                return True
        except Exception:
            pass
    return False


def _find_showing_view_combo(app, pyatspi):
    """Find the showing Devices view combo box (exposes Bus/Driver items)."""
    def search(acc):
        try:
            st = acc.getState()
            if acc.getRoleName() == "combo box" and st.contains(pyatspi.STATE_SHOWING):
                if (_find_item_with_parent(acc, "Bus") is not None
                        and _find_item_with_parent(acc, "Driver") is not None):
                    return acc
        except Exception:
            pass
        for i in range(acc.childCount):
            try:
                found = search(acc.getChildAtIndex(i))
                if found is not None:
                    return found
            except Exception:
                pass
        return None
    return search(app)


def _capture_gui_driver_view(app, pyatspi, outdir):
    """Switch the showing GUI Device view combo to Driver and dump separate outputs."""
    combo = _find_showing_view_combo(app, pyatspi)
    if combo is None:
        return False

    if (combo.name or "") != "Driver":
        try:
            combo.queryAction().doAction(0)  # ShowMenu on the showing a11y control
            time.sleep(0.5)
        except Exception:
            return False
        subprocess.run(["xdotool", "key", "Down", "Return"], check=False, capture_output=True)
        time.sleep(1.0)

    json.dump(_walk(app, pyatspi),
              open(f"{outdir}/gui-Devices-driver.json", "w"), indent=1)
    _shot(f"{outdir}/gui-Devices-driver.png")
    return True


def _shot(path):
    subprocess.run(["import", "-window", "root", "-display", os.environ["DISPLAY"], path],
                   check=False, capture_output=True)


def capture_gui(width, height, outdir):
    pyatspi = _pyatspi()
    os.makedirs(outdir, exist_ok=True)
    proc = subprocess.Popen(launch(GUI_BIN), stdout=open(f"{outdir}/gui.log", "w"),
                            stderr=subprocess.STDOUT)
    try:
        app = _find_app()
        if app is None:
            # A dead bridge must report as a harness fault, never as an app with
            # no controls -- otherwise a misconfigured run looks like a wall of
            # genuine design failures.
            json.dump({"harness_fault": "devmgr-gui never registered on the a11y bus"},
                      open(f"{outdir}/FAULT.json", "w"), indent=2)
            return 2

        # Size the window to the target. A resize, never an activate.
        subprocess.run(["xdotool", "search", "--name", "Device Manager",
                        "windowsize", str(width), str(height)],
                       check=False, capture_output=True)
        time.sleep(1.5)

        tabs_acc = _find_acc(app, "page tab list")
        for tab in TABS:
            target = None
            for i in range(tabs_acc.childCount):
                c = tabs_acc.getChildAtIndex(i)
                if (c.name or "") == tab:
                    target = c
            if target is None:
                continue
            # Focus-free AT-SPI activation: no pointer, no /dev/uinput, no
            # foreground steal.
            try:
                target.queryAction().doAction(0)
            except Exception:
                pass
            time.sleep(1.2)
            tree = _walk(app, pyatspi)
            json.dump(tree, open(f"{outdir}/gui-{tab}.json", "w"), indent=1)
            _shot(f"{outdir}/gui-{tab}.png")

            # docs/DESIGN.md 10.1: list rows elide long values, and the full
            # value is always reachable in the detail pane. Only checkable with
            # a device set that is guaranteed to contain a long value, which is
            # what the umockdev fixture provides (task 3.5).
            if tab == "Devices":
                _select_long_row(app, pyatspi, outdir)
                _capture_gui_driver_view(app, pyatspi, outdir)
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()


# --------------------------------------------------------------------------
# TUI -- a fixed-size pane and capture-pane. No driver (D3).
# --------------------------------------------------------------------------
def _capture_tui_longrow(sess, outpath):
    """Select the fixture's 86-char long-named row via filter, focus the detail
    pane with Tab, scroll through it, and return cleanly to the unfiltered list."""
    subprocess.run(["tmux", "send-keys", "-t", sess, "/"], check=False)
    time.sleep(0.4)
    subprocess.run(["tmux", "send-keys", "-t", sess, "-l", "Extremely Long"], check=False)
    time.sleep(0.4)
    subprocess.run(["tmux", "send-keys", "-t", sess, "Enter"], check=False)
    time.sleep(0.6)
    frames = [
        subprocess.run(["tmux", "capture-pane", "-p", "-t", sess],
                       capture_output=True, text=True).stdout
    ]
    # Focus detail pane with Tab and scroll down so wrapped bottom fields land on screen.
    subprocess.run(["tmux", "send-keys", "-t", sess, "Tab"], check=False)
    time.sleep(0.4)
    for _ in range(3):
        subprocess.run(["tmux", "send-keys", "-t", sess, "PageDown"], check=False)
        time.sleep(0.4)
        frames.append(
            subprocess.run(["tmux", "capture-pane", "-p", "-t", sess],
                           capture_output=True, text=True).stdout
        )
    # Escape returns Detail -> List (never exits), then clear filter via '/' + Escape.
    subprocess.run(["tmux", "send-keys", "-t", sess, "Escape"], check=False)
    time.sleep(0.4)
    subprocess.run(["tmux", "send-keys", "-t", sess, "/"], check=False)
    time.sleep(0.3)
    subprocess.run(["tmux", "send-keys", "-t", sess, "Escape"], check=False)
    time.sleep(0.6)
    with open(outpath, "w") as fh:
        fh.write("\n---FRAME---\n".join(frames))


def capture_tui(width, height, outdir, no_color=False, glyph_mode="unicode"):
    os.makedirs(outdir, exist_ok=True)
    tier_tag = "asc" if glyph_mode == "ascii" else "uni"
    sess = f"dv{width}x{height}{tier_tag}{'nc' if no_color else ''}"
    env = "LC_ALL=C.UTF-8 "
    if no_color:
        env += "NO_COLOR=1 "
    subprocess.run(["tmux", "kill-session", "-t", sess], check=False, capture_output=True)
    argv = launch(TUI_BIN)
    if glyph_mode == "unicode":
        argv = argv + ["--unicode"]
    # In ascii mode inside tmux, tmux defaults to Ascii without needing --ascii
    # (so Ansi16+Ascii vs None+Ascii are both exercised authentically).
    tier_suffix = "-ascii" if glyph_mode == "ascii" else ""
    nc_suffix = "-nocolor" if no_color else ""
    suffix = f"{tier_suffix}{nc_suffix}"
    stderr_log = f"{outdir}/tui{suffix}.stderr.log"
    cmd = " ".join(shlex.quote(a) for a in argv) + f" 2>{shlex.quote(stderr_log)}"
    subprocess.run(["tmux", "new-session", "-d", "-s", sess, "-x", str(width),
                    "-y", str(height), f"{env}{cmd}"], check=True)
    time.sleep(4)
    try:
        for tab in TABS:
            pane = subprocess.run(["tmux", "capture-pane", "-p", "-t", sess],
                                  capture_output=True, text=True).stdout
            with open(f"{outdir}/tui-{tab}{suffix}.txt", "w") as fh:
                fh.write(pane)
            if tab == "Devices":
                # 'v' toggles Bus/Driver view from the focused Devices list.
                subprocess.run(["tmux", "send-keys", "-t", sess, "v"], check=False)
                time.sleep(1.2)
                driver_pane = subprocess.run(["tmux", "capture-pane", "-p", "-t", sess],
                                             capture_output=True, text=True).stdout
                with open(f"{outdir}/tui-Devices-driver{suffix}.txt", "w") as fh:
                    fh.write(driver_pane)
                if not no_color and glyph_mode == "unicode":
                    # Return to Bus view before capturing long-row detail recovery so
                    # Driver view color vs NO_COLOR captures keep identical selection.
                    subprocess.run(["tmux", "send-keys", "-t", sess, "v"], check=False)
                    time.sleep(0.6)
                    _capture_tui_longrow(sess, f"{outdir}/tui-Devices-longrow.txt")
            # 'm' cycles tabs -- the single tab-entry path the app itself uses.
            subprocess.run(["tmux", "send-keys", "-t", sess, "m"], check=False)
            time.sleep(1.5)
    finally:
        subprocess.run(["tmux", "kill-session", "-t", sess], check=False,
                       capture_output=True)
    return 0


def capture_tui_resize_recovery(outdir):
    """Verify sub-minimum (<80x24) degradation and clean recovery back to 80x24."""
    os.makedirs(outdir, exist_ok=True)
    sess = "dv_resize"
    subprocess.run(["tmux", "kill-session", "-t", sess], check=False, capture_output=True)
    stderr_log = f"{outdir}/tui-resize.stderr.log"
    argv = launch(TUI_BIN) + ["--unicode"]
    cmd = " ".join(shlex.quote(a) for a in argv) + f" 2>{shlex.quote(stderr_log)}"
    subprocess.run(["tmux", "new-session", "-d", "-s", sess, "-x", "80", "-y", "24",
                    f"LC_ALL=C.UTF-8 {cmd}"], check=True)
    time.sleep(3)
    try:
        subprocess.run(["tmux", "resize-window", "-t", sess, "-x", "70", "-y", "20"],
                       check=False)
        time.sleep(1.0)
        submin = subprocess.run(["tmux", "capture-pane", "-p", "-t", sess],
                                capture_output=True, text=True).stdout
        with open(f"{outdir}/tui-submin.txt", "w") as fh:
            fh.write(submin)

        subprocess.run(["tmux", "resize-window", "-t", sess, "-x", "80", "-y", "24"],
                       check=False)
        time.sleep(1.0)
        recovered = subprocess.run(["tmux", "capture-pane", "-p", "-t", sess],
                                   capture_output=True, text=True).stdout
        with open(f"{outdir}/tui-recovered.txt", "w") as fh:
            fh.write(recovered)
    finally:
        subprocess.run(["tmux", "kill-session", "-t", sess], check=False,
                       capture_output=True)


GUI_SIZES = [(1024, 640), (800, 520)]
TUI_SIZES = [(120, 32), (100, 28), (80, 24)]


def sweep(outdir):
    """Every view x every size for ONE posture, inside ONE session.

    One session per posture is deliberate. The backends are named owners on a
    shared system bus, so starting and tearing them down once per size raced:
    a session could find the previous one's name still held, abort its own
    double, and then verify a posture that was not the one it asked for.
    """
    rc = 0
    for (w, h) in GUI_SIZES:
        rc |= capture_gui(w, h, f"{outdir}/gui/{w}x{h}")
    for (w, h) in TUI_SIZES:
        capture_tui(w, h, f"{outdir}/tui/{w}x{h}", no_color=False, glyph_mode="unicode")
        capture_tui(w, h, f"{outdir}/tui/{w}x{h}", no_color=True, glyph_mode="unicode")
        capture_tui(w, h, f"{outdir}/tui/{w}x{h}", no_color=False, glyph_mode="ascii")
        capture_tui(w, h, f"{outdir}/tui/{w}x{h}", no_color=True, glyph_mode="ascii")
    capture_tui_resize_recovery(f"{outdir}/tui")
    return rc


if __name__ == "__main__":
    if sys.argv[1] == "sweep":
        sys.exit(sweep(sys.argv[2]))
    mode, w, h, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
    if mode == "gui":
        sys.exit(capture_gui(w, h, out))
    nc = len(sys.argv) > 5 and sys.argv[5] == "nocolor"
    sys.exit(capture_tui(w, h, out, no_color=nc))
