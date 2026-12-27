# Read-Only Hardware Diagnostics

*   **Author:** cristianfritis
*   **Status:** Ready for review
*   **Date:** 2026-12-02
*   **Predecessor:** `concepts_brief.md` (revision 3, Goldfish pass 1), `docs/BACKLOG.md`
*   **Depends on:** recovery program slice 1b (`docs/designs/devmgrd-store-integrity.md`).
    No code from this stage lands before 1b closes.

--------------------------------------------------------------------------------

## How to read this document

The document has two levels.

*   **Part A — Stage architecture and contracts** covers all four slices:
    `diag-views`, `diag-hardware`, `diag-kmsg`, `diag-kmsg-follow`. It fixes what must
    not change between slices: the boundary of each slice, where shared logic lives, the
    D-Bus method that `diag-kmsg` introduces and `diag-kmsg-follow` reuses, the path
    validation on that method, and the systemd unit change.
*   **Part B — Detailed implementation plan** covers `diag-views` only, file by file,
    ready to implement once 1b closes. The file-by-file plans for `diag-hardware`,
    `diag-kmsg` and `diag-kmsg-follow` are written when each slice is proposed as its own
    OpenSpec change, against the code as it is then.

If a later slice's plan needs to change a Part A contract, that is a design change to
this document, not a detail of the slice.

## Overview

cross-device-manager lists devices in a Qt 6 GUI, an FTXUI terminal UI and a CLI, and
can enable, disable and restore them through the privileged daemon `devmgrd`. It does not
help a user answer two common questions: "where is the device I am looking for?" and "why
is this device not working?".

This stage adds read-only diagnostics, in four slices shipped in order:

1.  **`diag-views`** — search by modalias, driver and sysfs path (device instance ID on
    Windows), and a Driver view next to the existing Bus view.
2.  **`diag-hardware`** — PCIe link state judged against what the slot allows, IOMMU
    group membership, and badges for devices whose driver is available but not bound.
3.  **`diag-kmsg`** — the kernel log lines that belong to one device, read from
    `/dev/kmsg`, shown on request and refreshed on request.
4.  **`diag-kmsg-follow`** — the same log, appended live while the user watches.

No slice adds a way to change hardware state. The target user is a Linux desktop user
or administrator; on Windows, the GUI and CLI get the parts that have a native
equivalent.

## The Problem

**Finding a device is slow.** The device list has one layout, grouped by bus. The filter
matches the display name, the kernel name, `VID:PID` and the bus
(`app/src/device_list_vm.cpp:24-27`). A user who knows the modalias from a forum post,
or wants every device the `btusb` driver serves, or has a sysfs path from an error
message, cannot find the device from that fact. The data is already there:
`core::Device` carries `hardwareId` (the modalias on Linux), `boundDriver` and `nativeId`
(the sysfs path on Linux, the device instance ID on Windows)
(`core/include/devmgr/core/models.hpp:41-56`). It is not searchable and not groupable.

**USB devices hide their real driver.** A USB device node is bound to the generic `usb`
driver. The driver that does the work (`snd-usb-audio`, `btusb`, `uvcvideo`) is bound to
each USB interface. Interfaces are listed today as rows beside their parent, but nothing
groups them by driver or names the parent next to them.

**Hardware faults are invisible.** A GPU or NVMe drive that negotiated fewer PCIe lanes
than the slot provides runs slower with no visible sign. A device whose kernel module
exists but did not bind looks the same as a healthy device. The IOMMU group, which a user
must know before passing a device to a virtual machine, is not shown.

**The reason a device fails is in the kernel log, which the app does not read.** Today
the user opens a terminal and runs `dmesg | grep`. That output mixes every device that
shares a driver, and on Debian and Ubuntu (`kernel.dmesg_restrict=1`) it needs root. The
project supports systems without systemd, so `journalctl` is not an answer.

**Proposed solution.** Make the existing device fields searchable and groupable; read
the PCIe, IOMMU and driver facts sysfs already exposes without privileges; and read
`/dev/kmsg` filtered to one device, directly when the kernel allows it and through
`devmgrd` with polkit authorization when it does not. Each step ships separately and is
read-only.

## Goals

Stage-wide:

*   Every new fact and choice appears with the same meaning and wording in the GUI, the
    TUI and the CLI, as `docs/DESIGN.md` §9 requires. The TUI stays Linux-only.
*   No new hardware write verb.
*   D-Bus stays additive under `docs/COMPATIBILITY-POLICY.md`: one new method, introduced
    by `diag-kmsg`, fixed in that slice, and reused unchanged by `diag-kmsg-follow`.
*   `kernel.dmesg_restrict` is never bypassed. No polkit prompt appears because the app
    started.
*   No dependency on systemd or `journalctl` for any feature.
*   All parsing and correlation is tested with fixed fixtures; each slice has a VM smoke.

Per slice:

*   **`diag-views`**
    *   Typing a modalias, a driver name, or a sysfs path / device instance ID (or a
        substring of one) into the filter finds the device on GUI and TUI.
    *   A Driver view groups devices by bound driver. USB interfaces appear under their
        own driver, with a parent-name suffix when needed to identify the omitted USB
        parent. Bus keeps its current labels. Devices with no bound driver appear in one
        group of their own.
    *   The CLI offers the same grouping and the same search.
    *   Windows GUI and CLI get the same search and Driver view from native properties.
*   **`diag-hardware`**
    *   A PCI device shows current link width and speed against the effective maximum,
        `min(device maximum, maximum of the port above it)`. Only a width below the
        effective maximum, with the device powered on and the link up, is a warning.
        A card limited by its slot is shown neutrally. Speed alone is never a warning.
    *   A PCI device shows its IOMMU group number and the other devices in the group.
    *   A device shows a warning badge only when a kernel module matches its modalias,
        no driver is bound, and the user did not disable it through the app.
*   **`diag-kmsg`**
    *   Opening a device's log shows the `/dev/kmsg` records that belong to that device
        and to its child nodes (network interface, block device, character device), and
        Refresh adds what arrived since.
    *   On `dmesg_restrict=1` the log is obtained through `devmgrd` after polkit
        authorization, filtered by the daemon to that one device.
    *   The log states its own limits: only records the kernel tagged with a device, and
        only what is still in the kernel ring buffer; lost records are marked.
*   **`diag-kmsg-follow`**
    *   A "Follow live" toggle (CLI `--follow`) appends new records without a prompt.
        When the cached authorization expires, follow pauses and offers to resume.

## Non-Goals

*   Any new hardware write verb: runtime power management, wakeup, rfkill, ASPM, PCI bus
    rescan, persistent modprobe blacklist. These wait for recovery program slice 2.
*   Reading back sysfs after enable or disable. Back to the backlog with the write
    program; asynchronous driver probe makes an immediate read-back unreliable.
*   Static "needs authorization" markers on actions.
*   A Type view. It needs a cross-platform list of device types; separate later slice.
*   Kernel messages without a device tag (`pr_err` and similar), messages already
    evicted from the ring buffer, `journalctl`, `/var/log` files.
*   D-Bus signals from `devmgrd`.
*   Windows Event Log or SetupAPI logs; IOMMU information on Windows.
*   SMART/NVMe health, hwmon, EDID, DMI, PipeWire, nl80211, HTML export, remote
    inspection. All stay in `docs/BACKLOG.md`.

## Open Questions

*   ~~Windows parent of a USB interface~~ — resolved in Part B: the Windows enumerator
    reads the parent with `CM_Get_Parent`.
*   ~~CLI form of grouping and search~~ — resolved in Part B: `--filter` and `--view` on
    `devices list`; grouped JSON only with `--view`.
*   **systemd unit form for `/dev/kmsg` (`diag-kmsg`)**: `PrivateDevices=yes` builds a
    private `/dev` without `/dev/kmsg`; `DeviceAllow=` opens the device cgroup but does
    not create the node. The likely form is `BindReadOnlyPaths=/dev/kmsg` with
    `DeviceAllow=/dev/kmsg r`. To verify against current systemd documentation and a
    smoke under systemd.
*   **Cost of one scan (`diag-kmsg`)**: `/dev/kmsg` cannot seek to a sequence number, so
    every call reads from the oldest record. Scan time on a real ring size is unmeasured.
    If one scan blocks other clients noticeably, moving the scan off the bus thread moves
    from `diag-kmsg-follow` into `diag-kmsg`.
*   **Disabled-list error semantics (`diag-hardware`)**: badges read
    `ListDisabledDevices`; the meaning of its errors is being redefined by recovery 1b
    (finding B13). `diag-hardware` uses whatever 1b defines.
*   **Badges on Windows (`diag-hardware`)**: Windows reports device problem codes
    natively; whether badges use them or are omitted on Windows is undecided.

## Critical User Journeys (CUJs)

### CUJ 1: Find a device from a modalias or a sysfs path (`diag-views`)

*   **Given**: a Linux system with the GUI or TUI open, and a modalias such as
    `usb:v046DpC52B...` copied from a forum post, or a path such as
    `/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2` from an error message.
*   **When**: the user types a part of it into the filter.
*   **Then**: the list narrows to the matching device or devices, grouping and selection
    rules unchanged; `devmgr devices list` with the same search text prints the same
    devices.

### CUJ 2: See every device one driver serves (`diag-views`)

*   **Given**: a system with a USB headset that exposes an audio interface and a HID
    interface.
*   **When**: the user switches to the Driver view.
*   **Then**: the headset's audio interface appears under `snd-usb-audio` and its HID
    interface under `usbhid`, with the headset's name appended when it differs from the
    interface name; no large group named `usb` appears; the same grouping is available
    in the TUI and the CLI.

### CUJ 3: Spot a GPU on fewer lanes than its slot provides (`diag-hardware`)

*   **Given**: an x16 GPU in an x16 slot that negotiated x8, and a second x16 card in an
    x4 slot running at x4.
*   **When**: the user selects each card.
*   **Then**: the first shows "Degraded" for link width, as a warning; the second shows
    "Limited by slot", neutral; neither shows a warning because the link speed dropped
    while idle.

### CUJ 4: Learn that a driver exists but did not bind (`diag-hardware`)

*   **Given**: a device whose modalias matches a module in `modules.alias`, with no
    driver bound, not disabled through the app.
*   **When**: the device list loads.
*   **Then**: the device carries a warning badge; a device the user disabled shows as
    disabled with no warning; a host bridge with no driver shows nothing.

### CUJ 5: Read one device's kernel log on Ubuntu (`diag-kmsg`)

*   **Given**: Ubuntu with `kernel.dmesg_restrict=1`, `devmgrd` installed with the
    shipped systemd unit, and two USB storage sticks plugged in. The user disables and
    re-enables the first stick through the app, which makes the kernel log its
    re-enumeration (`usb 1-1: new ... USB device`, `usb-storage 1-1:1.0: USB Mass Storage
    device detected`, `scsi host…: usb-storage 1-1:1.0`, `sd …: [sdX] Attached SCSI
    removable disk`).
*   **When**: the user opens the log for the first stick.
*   **Then**: polkit asks for authorization once; the log shows those re-enumeration
    records, including the ones tagged with the stick's SCSI and block child nodes, and
    no records from the second stick even though both use the `usb-storage` driver;
    Refresh within the polkit grant period adds new records without a second prompt; the
    CLI command for the same device prints the same records. The same sequence is the
    `diag-kmsg` VM smoke, because it can be triggered on demand.

### CUJ 6: Watch a device while re-plugging it (`diag-kmsg-follow`)

*   **Given**: a USB device's log open with "Follow live" on.
*   **When**: the user unplugs and re-plugs the device, then waits past the polkit grant
    period.
*   **Then**: the new records appear without a prompt; when the grant expires, follow
    pauses with a "Resume" action instead of opening an authentication dialog.

### CUJ 7: Use the new views on Windows (`diag-views`)

*   **Given**: the Windows GUI or CLI.
*   **When**: the user searches by hardware ID or device instance ID, or switches to the
    Driver view.
*   **Then**: search and grouping work from native properties; no row appears for IOMMU
    or kernel log in later slices, and the log action reports that it is not supported on
    Windows.

--------------------------------------------------------------------------------

# Part A — Stage Architecture and Contracts

## Technical Plan (Architecture)

### A.1 Where each piece lives

The project's layering stays as it is: `core` holds pure types and pure logic, the PAL
(`core/include/devmgr/pal/`) declares interfaces, `platform/linux` and `platform/windows`
implement them, `app` holds view models shared by GUI and TUI, and `daemon` holds
`devmgrd`. The rule for this stage: **platforms collect raw facts; `core` judges; view
models arrange; surfaces render.** No judgement is made twice and no surface computes a
fact.

```text
                 ┌──────────────────────── core (pure) ────────────────────────┐
                 │ Device + PcieLink + IommuGroupRef + aliasModules  (types)   │
                 │ judgePcieLink()  driverBadge()                (diag-hardware)│
                 │ kmsg record parser, key matching, cursor/tail (diag-kmsg)   │
                 └───────▲───────────────────────▲──────────────────▲──────────┘
                         │ facts                 │ pure calls       │ pure calls
  platform/linux ────────┴──┐            app (view models)          │
   udev mapper (+sysfs reads,│    DeviceListVM: filter, Bus/Driver   │
   kmod_ctx, caches per pass)│    grouping, badges per row            │
   KmsgReader (IKernelLog)   │    DeviceDetailVM: PCIe/IOMMU rows,    │
  platform/windows ──────────┤      kernel-log section                │
   devnode mapper (+DEVPKEY) │    ApplicationFacade::deviceLog():     │
   (IKernelLog = refusing)   │      direct IKernelLog → on Permission │
                             │      → IPrivilegedChannel             │
                             │                                        │
            GUI (Qt) ◄───────┴──── TUI (FTXUI, Linux) ──── CLI         │
                                                                       │
  daemon devmgrd: RequestProcessor::readDeviceLogs ────────────────────┘
     B3 path check → IAuthority(read-kernel-log, interactive) → IKernelLog (same Linux impl)
```

| Piece | Lives in | Introduced by | Reused by |
|---|---|---|---|
| Search text (adds `hardwareId`, `boundDriver`, `nativeId`, parent name), grouping (Bus, Driver), USB-parent rule, row labels | `core` (new `core/.../device_grouping.hpp`), pure; called by `DeviceListVM` and the CLI | `diag-views` | `diag-hardware` (badges per row) |
| View selection state, rows, selection | `DeviceListVM` | `diag-views` | — |
| `Device::parent` on Windows (`CM_Get_Parent`) | Windows devnode enumerator + mapper | `diag-views` | — |
| `PcieLink`, `IommuGroupRef`, `aliasModules` on `core::Device` | `core/include/devmgr/core/models.hpp` | `diag-hardware` | — |
| Filling those fields | Linux udev mapper; Windows devnode mapper (PCIe only) | `diag-hardware` | — |
| `judgePcieLink`, `driverBadge`, "expected without driver" list | `core` (new `core/.../diagnostics.hpp`) | `diag-hardware` | — |
| `/dev/kmsg` record parser, key matching, cursor and tail logic | `core` (new `core/.../kernel_log.hpp`) | `diag-kmsg` | `diag-kmsg-follow` |
| `pal::IKernelLog` interface + capability flag `kernelLog` + refusing impl | PAL | `diag-kmsg` | `diag-kmsg-follow` |
| `KmsgReader` (opens `/dev/kmsg`, builds the device key set from sysfs) | `platform/linux` | `diag-kmsg` | daemon and client, same code |
| `ReadDeviceLogs` D-Bus method, polkit action, unit change | `daemon/`, `platform/linux/.../dbus_contract.hpp` | `diag-kmsg` | `diag-kmsg-follow` (unchanged) |
| Interaction flag on `IAuthority::checkAuthorized` | `daemon/` | `diag-kmsg` (always `true` from Refresh) | `diag-kmsg-follow` (`false`) |
| Scan off the bus thread; follow timer; pause/resume | `daemon/`, `app` | `diag-kmsg-follow` (moves earlier if A.6 budget fails) | — |

`diag-views` adds no field, no interface, no daemon change. (Changed at Part B: search and
grouping moved from `DeviceListVM` to `core`, because `devmgr_cli_lib` links only
`devmgr_core` and the CLI must run the same code; Windows starts filling the existing
`Device::parent`.) Each later slice only adds;
none edits what an earlier slice introduced except to consume it.

### A.2 Device model additions (`diag-hardware`)

Author decision: typed raw facts on `core::Device`, filled by the enumerator; judgement
in `core`.

*   `std::optional<PcieLink> pcieLink` — set for PCI functions that expose link
    attributes. Fields: current width, maximum width, current speed, maximum speed
    (speed as an integer in units of 0.1 GT/s, parsed from strings such as
    `8.0 GT/s PCIe`), the same two maxima of the port above the device (optional: absent
    at a root port or when unreadable), and the device power state (`D0`, `D3hot`,
    `D3cold`, unknown) from `power_state`.
*   `std::optional<IommuGroupRef> iommuGroup` — group number and the number of members
    in `/sys/kernel/iommu_groups/<n>/devices`.
*   `std::optional<std::vector<std::string>> aliasModules` — modules whose alias matches
    the device's modalias. `nullopt` means "not looked up" (a driver is bound, there is no
    modalias, or the platform has no such database); an empty vector means "looked up,
    none matched".

Cost rules on Linux, per enumeration pass: one `kmod_ctx`, consulted only for devices
with no bound driver and a non-empty modalias; the port above each PCI device read once
and cached by path; each IOMMU group directory read once and cached by number. Windows
fills `pcieLink` from `DEVPKEY_PciDevice_CurrentLinkSpeed`, `CurrentLinkWidth`,
`MaxLinkSpeed` and `MaxLinkWidth` (the port maxima are the same properties read on the parent devnode, located
through the parent instance ID that `diag-views` adds), and leaves `iommuGroup` and `aliasModules` unset.

Judgement in `core`:

*   `judgePcieLink(PcieLink)` → `Degraded` (width below `min(device max, port max)`),
    `LimitedBySlot` (width at that minimum and device max above port max), `Normal`, or
    `NotJudged`. `NotJudged` covers: power state not `D0`, current width 0, the invalid
    value 63, or a missing port maximum. Speed below the effective maximum adds an
    information note only; it never changes the verdict.
*   `driverBadge(Device, DisabledLookup)` → `NotBoundModuleAvailable` (warning),
    `NoDriverInKernel` (information), or none. The disabled lookup has three states:
    disabled, not disabled, unknown. **Unknown never produces a warning.** That covers a
    daemon that is down, the CLI (which does not contact the daemon for inventory under
    the `cli-inventory` spec), and Windows. Devices in the "expected without driver"
    list (host bridges, PCI-to-PCI bridges handled by the PCI core, platform devices
    with no modalias) get no badge.
*   IOMMU members: `core` groups the enumerated list by group number. When the member
    count from sysfs is larger than the number found in the list, the detail adds
    "+K devices not listed". On x86 the enumerated `pci` and `platform` subsystems cover
    every member (checked on the author's host: 30 groups, 37 `pci` + 1 `platform`
    members); on ARM, members on buses such as `amba` are counted but not listed.

### A.3 Kernel log path (`diag-kmsg`)

**Record source.** Every `/dev/kmsg` read returns one record:
`<priority>,<seq>,<timestamp_us>,<flags>;<text>` followed by optional continuation lines
`␠SUBSYSTEM=<subsys>` and `␠DEVICE=<key>`. The kernel escapes non-printable bytes in
`<text>` as `\xNN`, so text is ASCII and safe as a D-Bus string. The parser in `core` is
pure and runs on byte buffers from fixtures.

**Key set for one device.** `KmsgReader` builds it on every request from the device's
canonical sysfs directory:

*   `+<subsystem>:<sysname>` for the device and for each descendant directory with a
    `subsystem` link;
*   `n<ifindex>` from each `net/<if>/ifindex`;
*   `b<maj>:<min>` or `c<maj>:<min>` from each `dev` file (`b` when the `subsystem` link
    is `block`).

Stop rule for the walk: never follow symbolic links; do not descend into a child whose
`subsystem` is one of the enumerated subsystems (`pci`, `usb`, `platform`, `virtio`),
because that child is its own row with its own log; **exception:** a `usb_device`
descends into its own `usb_interface` children. Caps: depth 16, 4096 directories; when
a cap is hit the set built so far is used and the reply says so (`key_set_truncated`).

Scope sentence shown by every surface: *"Shows kernel messages tagged with this device or
its child nodes that are still in the kernel buffer. Messages without a device tag, and
most block-layer I/O errors, are not included."* (Most `netdev_*` messages carry the
parent device's own key, so NICs are covered; the `n<ifindex>` key catches the rest.)

**Direct or daemon.** `ApplicationFacade::deviceLog(device, query, interactive)` is the
only place that chooses. It calls `IKernelLog::read` in the client process first. If the
open of `/dev/kmsg` fails with `EPERM` or `EACCES` (`dmesg_restrict=1`, or a node mode of
0640/0600), the reader returns `Permission`, and the facade calls
`IPrivilegedChannel::readDeviceLogs` with the same query. Both paths build the key set with the same
`KmsgReader` in `platform/linux` (the brief placed the key-set builder in `core`; it reads
sysfs, so it stays in the platform layer, and the shared-code goal holds). Any other error is reported as
is. On Windows, `IKernelLog` is the refusing implementation and the capability flag is
false, so the log section is absent and the CLI command reports "not supported on
Windows".

**Daemon method.** `RequestProcessor::readDeviceLogs(caller, path, query, interactive)`:

1.  **Path check (B3).** Canonicalize; require it strictly under `<sysfs>/devices`;
    reject anything under `<sysfs>/devices/virtual/`; require the directory's own
    `subsystem` link to resolve to exactly `<sysfs>/bus/<name>` with `<name>` in the
    allowlist `pci`, `usb`, `platform`, `virtio` (a link into `<sysfs>/class/…` fails).
    Reject `/sys/devices` itself, bus roots and any directory without a matching
    `subsystem` link with `NotFound`. The allowlist is the same constant the enumerator
    matches (`udev_field_mapping.hpp`), not a second copy. This is stricter than the
    existing `canonicalContained`, which stays unchanged for the write verbs.
2.  **Authorize** action `org.devmgr.read-kernel-log` with the request's `interactive`
    flag. Not authorized → `NotAuthorized`.
3.  **Read** with the same `KmsgReader` the client uses, then encode.

### A.4 The `ReadDeviceLogs` contract (fixed by `diag-kmsg`, ApiVersion 5)

```text
ReadDeviceLogs(
    in  s  sysfs_path,      # frozen naming convention, as SetDeviceEnabled
    in  t  after_seq,       # ignored when from_start is true
    in  b  from_start,
    in  u  limit,           # 1..1000; larger values are clamped to 1000
    in  b  interactive,     # true: polkit may prompt; false: cached grant only
    out aa{sv} records,
    out a{sv}  meta)
```

Record keys (all present in every record):

| Key | Type | Meaning |
|---|---|---|
| `seq` | `t` | kernel sequence number |
| `priority` | `u` | syslog level 0–7 |
| `facility` | `u` | syslog facility |
| `timestamp_us` | `t` | microseconds since boot |
| `text` | `s` | message, with the kernel's `\xNN` escaping |
| `device_key` | `s` | the `DEVICE=` value that matched |

Meta keys:

| Key | Type | Meaning |
|---|---|---|
| `next_seq` | `t` | last-processed cursor; omitted only if the initial scan read no records |
| `lost` | `b` | unread records were overwritten |
| `truncated` | `b` | more matching records exist than were returned |
| `first_available_seq` | `t` | oldest sequence read in the scan; `0` if no record was read |
| `key_set_truncated` | `b` | the subtree walk hit a cap |

Cursor rules: pass `next_seq` directly as `after_seq` on the next page, Refresh or
Follow call, without adding one. `after_seq` is an exclusive lower bound.

*   **`from_start = true`** — scan the whole buffer and return the **newest** `limit`
    matching records, oldest first. `truncated` is true if older matches were dropped.
    `next_seq` is the last scanned sequence, even if nothing matched. If no record was
    read, omit only `next_seq`: there is no cursor yet, so retry with `from_start = true`.
    A present `next_seq = 0` is a real cursor, not an empty-scan sentinel.
*   **`from_start = false`** — return matching records with `seq > after_seq`, **oldest
    first**, up to `limit`. If another match remains, set `truncated = true` and return
    the last returned `seq` as `next_seq`; read-ahead must not advance the cursor past it.
    Otherwise advance to the last scanned `seq > after_seq`, including scanned
    nonmatches. If no newer records were scanned, return `next_seq = after_seq` unchanged.
*   **`lost`** — on an incremental scan with a record to compare, check
    `first_available_seq > after_seq && first_available_seq - after_seq > 1` in that
    order. The subtraction is safe even at `UINT64_MAX`. An initial scan does not infer
    loss before it started. In either mode, `EPIPE` during the scan sets `lost = true`;
    continue reading from the oldest available record.

Example: with matches `100` and `101`, a page after `99` with `limit = 1` returns `100`
and `next_seq = 100`. The next call uses `after_seq = 100`, so `101` satisfies
`seq > after_seq` and is returned. The same handoff applies if `101` arrives after an
initial scan ending at `100`.

Errors: `NotFound` (path check failed or device vanished), `NotAuthorized`,
`InvalidArgs` (`limit` = 0), `Unsupported` (`/dev/kmsg` absent), `Io` (any other read
failure). The client decodes records and meta in one shared helper next to
`DbusPrivilegedChannel`. Ignore unknown keys. Require all listed keys except that an
initial reply with empty `records`, `truncated = false` and `first_available_seq = 0`
may omit `next_seq` to report that no record was scanned. A missing `next_seq` outside
that case, or any other missing required key, is `Io`.

Compatibility: ApiVersion 4 → 5, one additive method, no existing method or error name
changes. A new client talking to an ApiVersion 4 daemon reports the daemon-path log as
"requires a newer devmgrd" and keeps the direct path. An old client never calls the
method.

### A.5 Privilege and the systemd unit (`diag-kmsg`)

Author decision: `CAP_SYSLOG` goes to `devmgrd`; no separate service. Changes to
`daemon/data/devmgrd.service`:

*   `ProtectKernelLogs=no` (it removes `CAP_SYSLOG` and hides `/dev/kmsg`).
*   `CapabilityBoundingSet=CAP_SYS_MODULE CAP_SYSLOG`.
*   Keep `PrivateDevices=yes` and expose only the log node read-only. Proposed form:
    `BindReadOnlyPaths=/dev/kmsg` with `DeviceAllow=/dev/kmsg r`. **To verify** against
    current systemd documentation and by a smoke run under systemd before the slice is
    accepted; the existing comment "No device nodes are ever opened" is replaced.
*   No change to `SystemCallFilter` (`open`/`read` are in `@system-service`) or
    `RestrictAddressFamilies`.

New polkit action `org.devmgr.read-kernel-log` in `daemon/data/org.devmgr.policy`:
`allow_any=no`, `allow_inactive=no`, `allow_active=auth_admin_keep`.
`docs/PRIVILEGE-AUDIT.md` gains a `CAP_SYSLOG` row and the action. Under OpenRC the
daemon runs without this sandbox, so the unit change has no effect there; the
`diag-kmsg` VM smoke must therefore run under systemd.

### A.6 Threading and cost

`devmgrd` handles one call at a time on the bus thread (`daemon/src/main.cpp:132`).
`/dev/kmsg` cannot seek to a sequence number, so each call reads every record in the
buffer. `diag-kmsg` measures the scan in the VM with the largest buffer it can configure
(`log_buf_len`); **budget: 100 ms per call at the 95th percentile**. Within budget, the
scan stays on the bus thread for `diag-kmsg` and moves off it in `diag-kmsg-follow`.
Over budget, moving the scan off the bus thread becomes part of `diag-kmsg`.

`diag-kmsg-follow` adds: client timer (one call every 2 s while follow is on, only while
the log is visible); `interactive = false` on every timer call; on `NotAuthorized`, the
client stops the timer and shows "Resume", which makes one interactive call. No state
is kept in the daemon between calls.

Client record limit (from `diag-kmsg`, since Refresh already appends): the GUI and TUI keep
at most **5000 records** per open log and drop the oldest when the limit is passed. When
that happens, the top of the log shows a note of its own: *"Older records not shown:
display limit of 5000 reached."* This note is separate from the "records lost" mark, which
means only that the kernel overwrote records before they were read; the two are never
merged. The CLI keeps no buffer: `devices log` prints what one call returns, and
`--follow` writes each record as it arrives.

### A.7 Surfaces per slice

| Slice | GUI (Qt) | TUI (FTXUI, Linux) | CLI |
|---|---|---|---|
| `diag-views` | View selector (Bus, Driver) next to the filter; wider search | `v` cycles Bus/Driver; wider search | `devices list [--filter <text>] [--view bus\|driver] [--json]` |
| `diag-hardware` | PCIe and IOMMU rows in details; badge in list | Same rows in detail pane; badge glyph + text | Same fields in `devices show`, `--json` |
| `diag-kmsg` | "Kernel log" section in details with Refresh | Log pane with refresh key | `devmgr devices log <id> [--json]` |
| `diag-kmsg-follow` | "Follow live" toggle, Resume | Follow key, Resume | `--follow` |

Wording, ordering and states come from shared view-model state, as `docs/DESIGN.md` §9
requires; each slice's spec carries the state table for its surfaces.

### A.8 Testing per slice

*   **`diag-views`**: `DeviceListVM` unit tests for search and grouping; GUI and TUI render
    tests; CLI output tests; Windows mapper tests; VM smoke.
*   **`diag-hardware`**: sysfs fixture trees (degraded, slot-limited, D3cold, root port,
    no driver with and without alias, user-disabled, unknown disabled list), IOMMU groups
    with an unlisted member; pure tests for `judgePcieLink` and `driverBadge`.
*   **`diag-kmsg`**: parser fixtures (continuation lines, escaping, all `DEVICE=` forms);
    subtree fixtures (xHCI with children, USB composite, NIC, block device, symlink loop,
    cap hit); A.4 cursor fixtures for the initial tail and adjacent `100`/`101` across
    paging, Refresh and Follow; an empty initial scan and retry versus real sequence `0`;
    an empty incremental scan retaining its cursor; a quiet device whose cursor advances
    across nonmatches and avoids spurious loss when the ring wraps; `EPIPE` in both modes;
    and no cursor wrap or spurious loss at `UINT64_MAX`. Daemon tests through
    `RecordingAuthority` for the interaction flag; IPC round trip including the empty
    initial reply, with separate checks that other missing required keys fail; VM smoke
    under systemd with `dmesg_restrict=1` using the usb-storage re-enable of CUJ 5.
*   **`diag-kmsg-follow`**: timer and pause/resume in view-model tests; non-interactive
    denial path in daemon tests; 5000-record limit and its note, kept apart from
    the lost mark, in view-model tests (first exercised by Refresh in `diag-kmsg`).

## Alternatives Considered

### Kernel log source and access

#### Alternative A: Read the kernel log through `journalctl -k`

*   **Pros**: Persistent across boots; structured fields; no ring-buffer limit.
*   **Cons**: Requires systemd-journald; the project supports OpenRC and other init
    systems, and the author's own host has no systemd.
*   **Reason for Rejection**: Rejected by author: ties a core diagnostic to one init
    system.

#### Alternative B: Always read the kernel log through `devmgrd`

*   **Pros**: One code path; one place to filter.
*   **Cons**: Needs a polkit check even where the kernel already lets the user read the
    log; adds prompts with no security gain; fails whenever the daemon is down.
*   **Reason for Rejection**: Rejected by author: the direct path costs nothing where it
    is allowed, and the facade's single fallback point keeps the two paths consistent.

#### Alternative C: A separate log-reader service holding only `CAP_SYSLOG`

*   **Pros**: Keeps `CAP_SYSLOG` out of the daemon that already loads modules.
*   **Cons**: A second binary, systemd unit, OpenRC script, D-Bus activation file and
    deb/rpm/tarball packaging; a second polkit client.
*   **Reason for Rejection**: Rejected by author: `devmgrd` already holds
    `CAP_SYS_MODULE`, which is equivalent to running code in the kernel, so the split
    adds operating cost without lowering the daemon's real power.

#### Alternative D: Pass an open `/dev/kmsg` descriptor from the daemon to the client

*   **Pros**: No per-call scan in the daemon; the client reads at its own pace.
*   **Cons**: The client reads the whole log, every device.
*   **Reason for Rejection**: Rejected: breaks the rule that the daemon returns only the
    requested device's records.

### Correlation

#### Alternative E: Match device addresses as text inside messages

*   **Pros**: Also catches messages printed without a device tag.
*   **Cons**: Heuristic; mixes devices that share a driver; misses messages that name the
    device another way.
*   **Reason for Rejection**: Rejected by author: `SUBSYSTEM=`/`DEVICE=` keys are exact.

#### Alternative F: Match only the device's own `+subsystem:name` key

*   **Pros**: No sysfs walk.
*   **Cons**: Misses records tagged with child nodes: SCSI hosts and disks under a USB
    stick, `b<maj>:<min>`, `c<maj>:<min>`, and the `n<ifindex>` records not emitted
    through the parent.
*   **Reason for Rejection**: Rejected by author: the log of a storage device or NIC would
    be close to empty. (Revision 2 of the brief overstated the NIC case: most `netdev_*`
    messages carry the parent's key. The decision stands on the storage and DRM cases.)

### Live updates and the D-Bus contract

#### Alternative G: Live follow through a new D-Bus signal

*   **Pros**: No polling; new records arrive immediately.
*   **Cons**: `devmgrd` has no signals today; a signal is broadcast unless sent unicast;
    the daemon would keep per-follower state and an open descriptor per follower.
*   **Reason for Rejection**: Rejected by author: cursor polling needs no daemon state.

#### Alternative H: Ship live follow in the first log slice

*   **Pros**: One delivery for the whole log feature.
*   **Cons**: Brings the polkit grant expiry (prompt from a timer, Goldfish B4) and repeated
    scans on the bus thread (B5) into the first release of the feature.
*   **Reason for Rejection**: Rejected by author after Goldfish pass 1: snapshot + Refresh
    first; the contract carries the cursor and the `interactive` flag so follow needs no
    new method.

#### Alternative I: Add the interaction choice later as a second method

*   **Pros**: A smaller first contract.
*   **Cons**: The daemon cannot tell a user's Refresh from a background poll, so follow
    would need a new method, breaking the "fixed contract" condition.
*   **Reason for Rejection**: Rejected by author: the `interactive` flag is in the
    signature from `diag-kmsg`.

#### Alternative J: Fixed D-Bus structs for records

*   **Pros**: Type-checked by sdbus; introspectable; no variants.
*   **Cons**: Adding a field later changes the signature, which the additive-only policy
    forbids, so it would need another method.
*   **Reason for Rejection**: Rejected by author: `aa{sv}` + `a{sv}` (the
    `ListDisabledDevices` precedent) keeps new keys additive.

#### Alternative K: JSON string reply (the snapshot precedent)

*   **Pros**: One serializer shared with the CLI's `--json`; additive keys.
*   **Cons**: Not introspectable; JSON escaping of driver-controlled text on a new path;
    parse and serialize cost on every call.
*   **Reason for Rejection**: Rejected by author: no JSON on the bus for a new method when a
    D-Bus-native precedent exists.

#### Alternative L: Validate the log path against a fresh enumeration on every call

*   **Pros**: Literally "a device in the current enumeration".
*   **Cons**: A full udev enumeration per call in the daemon; the daemon keeps no device
    list today.
*   **Reason for Rejection**: Rejected by author (Technical Plan approval, confirmed at
    Alternatives approval): the subsystem-link rule in A.3 (target checked against the
    allowlist of enumerated buses, `<sysfs>/devices/virtual/` rejected) blocks the same
    paths (`/sys/devices`, bus roots, class devices, arbitrary directories) without an
    enumeration; the only difference is that it also accepts a device that appeared
    milliseconds before the client's list caught up.

### Device data and judgement

#### Alternative M: A separate PAL diagnostics interface queried per device

*   **Pros**: `core::Device` unchanged; detail values fresh on every selection.
*   **Cons**: Two data sources for one list row, which can disagree after a hotplug; more
    wiring (facade, backend id, availability state).
*   **Reason for Rejection**: Rejected by author: typed raw facts on `Device` keep one
    source per row.

#### Alternative N: Raw facts as strings in `Device::properties`

*   **Pros**: No new types; the detail pane already renders `DetailField` rows.
*   **Cons**: Judgement would parse numbers back out of display strings.
*   **Reason for Rejection**: Rejected by author: judgement needs typed values.

#### Alternative O: Warn on any PCIe link below the device's own maximum

*   **Pros**: Simple rule.
*   **Cons**: False warnings for idle GPUs (speed) and for cards in narrower slots (width).
*   **Reason for Rejection**: Rejected by author: width judged against
    `min(device max, port max)`; speed never warns.

#### Alternative P: Badge every device with no bound driver

*   **Pros**: Simple rule; no module lookup.
*   **Cons**: Flags devices the user disabled and devices that never need a driver.
*   **Reason for Rejection**: Rejected by author: only "module available, not bound, not
    disabled" warns, and only when the disabled state is known.

#### Alternative Q: List IOMMU group members only from the enumerated device list

*   **Pros**: No extra sysfs reads.
*   **Cons**: Silently incomplete on platforms whose group members sit on buses the app
    does not enumerate (for example `amba` on ARM).
*   **Reason for Rejection**: Rejected by author: one `readdir` per group per pass gives
    the true member count, and the detail states how many members are not listed.

### Scope and ordering

#### Alternative R: Group USB devices under the generic `usb` driver

*   **Pros**: No special case in grouping.
*   **Cons**: Hides the driver that does the work.
*   **Reason for Rejection**: Rejected by author: interfaces group under their own driver
    with the parent name visible.

#### Alternative S: One change for the whole stage, or the two-slice split of revision 2

*   **Pros**: Fewer proposals and reviews.
*   **Cons**: The privileged log path changes IPC, polkit and the systemd unit; the view
    work changes none of these. Every Goldfish lens that addressed it asked for a finer
    split.
*   **Reason for Rejection**: Rejected by author: four slices, Type view separate.

#### Alternative T: Start this stage before recovery slice 1b

*   **Pros**: `diag-views` has no technical dependency on 1b.
*   **Cons**: Leaves the store-integrity program half done and the B13 defect visible;
    `diag-hardware` badges read the method whose errors 1b redefines.
*   **Reason for Rejection**: Rejected by author: 1b first.

#### Alternative U: Include post-write sysfs read-back and authorization markers

*   **Pros**: Closes two "mostly done" items from the gap matrix.
*   **Cons**: Read-back changes the daemon write path, and asynchronous probe makes an
    immediate read-back report false failures. A static marker carries no information
    when every write action needs polkit.
*   **Reason for Rejection**: Rejected by author: both go back to the backlog.

--------------------------------------------------------------------------------

# Part B — Detailed Implementation: `diag-views`

This part covers `diag-views` only. File-by-file plans for `diag-hardware`, `diag-kmsg` and
`diag-kmsg-follow` are written when each slice is proposed, against the Part A contracts and
the code as it stands then. `diag-views` code lands only after recovery slice 1b closes.

## B.1 Decisions this plan rests on

Author decisions (drafting, 2026-12-02):

1.  **Search and grouping are one pure module in `core`.** `devmgr_cli_lib` links only
    `devmgr_core`; the CLI must run the same code as GUI and TUI.
2.  **Generic USB parents are omitted from the Driver view.** A device on the USB bus whose
    bound driver is `usb` (Linux) or `usbccgp` (Windows), compared case-insensitively, is
    left out of the Driver view **when at least one other device in the full, unfiltered
    list names it as parent**. Without an enumerated child (for example a device with
    `authorized=0`, whose interfaces the kernel removed) it stays, under its driver's group.
3.  **The parent-name suffix is Driver-only.** Search text still includes the parent's
    display name in both views. The suffix compensates for the omitted parent in Driver;
    Bus already shows the parent as its own row (label rule in B.2).
4.  **Windows reads the parent** with `CM_Get_Parent` and `CM_Get_Device_IDW`. Any result
    other than `CR_SUCCESS` leaves the parent empty and the device is enumerated as
    before. A parent that is not in the enumerated list is ignored by every rule.
5.  **CLI:** `devmgr devices list [--filter <text>] [--view bus|driver] [--json]`. Without
    `--view` the output is unchanged: flat, in enumeration order, no headers; `--json` stays
    a flat array of device objects. With `--view`, human output has the same group headers,
    order, omissions and labels as GUI and TUI, and `--json` becomes
    `[{"group": "<label>", "devices": [<device object>, ...]}, ...]`. `group` is always a
    string, the same text as the human header (`"PCI"`, `"snd-usb-audio"`, `"No driver"`).

Mechanical decisions (assistant, accepted by author):

6.  TUI key `v` cycles Bus → Driver → Bus on the Devices tab while the list has focus.
7.  GUI: a `QComboBox` labelled "View" in the filter row, items "Bus" and "Driver".
8.  The "No driver" group comes last in the Driver view. Driver groups are ordered by name,
    case-insensitive. Rows inside a group are ordered by canonical name, as today.
9.  Default view is Bus. The choice is not saved between runs.
10. A filter that matches nothing shows `No devices match "<text>"` on all three surfaces
    (`docs/DESIGN.md` §5.1 already requires this sentence; no surface shows it today). The
    existing "(no devices)" rule for an empty enumeration is unchanged.

## B.2 The `core` module

New header `core/include/devmgr/core/device_grouping.hpp` (interface sketch, not code):

```text
enum class DeviceView { Bus, Driver }
displayView(DeviceView) -> "Bus" | "Driver"            // GUI items, TUI title, CLI help
parseView(string) -> optional<DeviceView>               // "bus" | "driver", for the CLI

struct DeviceIndex {                                     // built once per device snapshot
    vector<string>          searchText    // lowercase, one per device
    vector<optional<size_t>> parentIndex  // position of the enumerated parent, if any
    vector<bool>            omitInDriverView
}
buildDeviceIndex(const vector<Device>&) -> DeviceIndex

struct GroupedRow   { size_t index; string label; }      // label = row text without indent
struct DeviceGroup  { string header; vector<GroupedRow> rows; }
groupDevices(const vector<Device>&, const DeviceIndex&, string_view filter, DeviceView)
    -> vector<DeviceGroup>                               // empty groups are not returned

noMatchText(string_view filter) -> "No devices match \"<filter>\""
```

Rules inside `device_grouping.cpp`:

*   **Parent lookup.** A map from `DeviceId` to position, built once in `buildDeviceIndex`.
    A `parent` id not in the map gives no parent.
*   **Generic USB parent.** `bus == Usb`, `boundDriver` equal (case-insensitive) to one of
    `kGenericUsbParentDrivers = {"usb", "usbccgp"}`, and at least one device whose
    `parentIndex` points at it. Computed over the full list, before any filter.
*   **Search text** = lowercase of: canonical display name, `name`, `vendorId:productId`,
    bus enum name (all four as today), `hardwareId`, `boundDriver`, `nativeId`, and, for a
    child of a generic USB parent, the parent's canonical display name. Matching stays a
    substring match on the lowercase filter.
*   **Bus view.** Group order `Pci, Usb, Platform, Virtio, Other` (moved from
    `DeviceListVM::rebuild`); header `displayBus(bus)`; nothing omitted and no parent-name
    suffix. For the same devices, Bus rows stay byte-identical to today's rows.
*   **Driver view.** One group per `boundDriver` value, header is the driver name verbatim;
    devices with no `boundDriver` go to the group headed `No driver`, placed last. Generic
    USB parents are skipped.
*   **Row label.** Start with `<canonical name>`. Only in Driver, append
    ` — <parent canonical name>` for a child of an omitted generic USB parent whose
    canonical name differs from the parent's. In either view, append `  (<identity>)`
    only if `displayDeviceIdentity` is non-empty; otherwise omit the spaces and
    parentheses as today. `nameForRow` and the detail pane's "Name:" still return only the
    canonical name.
*   **Cost.** `buildDeviceIndex` is linear in devices and runs once per model change, as the
    haystacks do today. `groupDevices` is linear plus one sort per group and runs per
    keystroke, as today.

## B.3 File-by-file changes

### Core

| File | Change | Why |
|---|---|---|
| `core/include/devmgr/core/device_grouping.hpp` | **New.** The interface in B.2. | One implementation of search and grouping for three surfaces. |
| `core/src/device_grouping.cpp` | **New.** The rules in B.2. Uses `displayDeviceName`, `displayDeviceIdentity`, `displayBus`, `to_string(BusType)` from `device_presentation.hpp`. | Same. |
| `core/include/devmgr/core/device_json.hpp`, `core/src/device_json.cpp` | Add `groupedDeviceListToJson(devices, groups)`: an array of `{"group", "devices"}` objects; each device object is the existing `toObject` output, unchanged. `deviceListToJson` unchanged. | Grouped JSON for `--view --json` without a second device encoding. |
| `core/CMakeLists.txt` | Add `src/device_grouping.cpp` to `devmgr_core`. | Build. |
| `core/include/devmgr/core/EGM.md`, `core/src/EGM.md` | Add the new module to the interface list and its invariants (full-list child check, `No driver` last). | Keep the directory contracts true. |

### App (view model)

| File | Change | Why |
|---|---|---|
| `app/include/devmgr/app/device_list_vm.hpp` | Add `setView(core::DeviceView)`, `view()`, `viewName()` (from `displayView`). Replace `haystacks_` with a `core::DeviceIndex`. `appendRows` takes a `core::DeviceGroup`. Update the class comment ("grouped by bus" → "grouped by the selected view"). | VM owns the selection state; `core` owns the rules. |
| `app/src/device_list_vm.cpp` | Remove `haystackFor` and the local `kOrder`. `refreshSnapshot` calls `buildDeviceIndex`. `rebuild` calls `groupDevices(snapshot_, index_, filter_, view_)` and appends one header row per group (`── <header> ──`) and one row per `GroupedRow` (`"  " + label`); `rowName_` stays the canonical name. When the filter is non-empty and no group is returned, push one non-device row `noMatchText(filter_)`. `setView` stores the view and calls `rebuild()`; selection is kept by `DeviceId`, and clamps when the selected device is omitted in the new view (as for a vanished device). | Wire the core module; keep the parallel-vector contract and stable selection. |
| `app/EGM.md`, `app/src/EGM.md` | Note the view state and that grouping lives in `core`. | Contracts. |

### GUI (Qt)

| File | Change | Why |
|---|---|---|
| `gui/src/main_window.hpp` | Member `QComboBox* viewCombo_`. | New control. |
| `gui/src/main_window.cpp` | Next to `filterEdit_` (line ~403), build a row: `filterEdit_` (stretch), a `QLabel` "View", and `viewCombo_` with items from `displayView(Bus)`, `displayView(Driver)`. Accessible name "Device view". `currentIndexChanged` → `listVm_.setView(...)`. The row replaces the bare `filterEdit_` in `leftLayout`. No toolbar action and no shortcut. | `docs/DESIGN.md` §5.3 keeps the toolbar for commands; a view is navigation. `DeviceListModel` needs no change: headers are already rows with `isHeader` true. |
| `gui/src/EGM.md` | Mention the view selector. | Contracts. |

### TUI (FTXUI)

| File | Change | Why |
|---|---|---|
| `tui/src/tui_app.cpp` | On the Devices tab, with the list focused (the existing filter guard already stops character keys while the filter input has focus), `v` calls `listVm.setView(next)` and returns true. Pass `listVm.viewName()` into `DevicesView`. | Key binding. |
| `tui/src/views/devices_view.hpp` | Field `std::string viewName` on `DevicesView`. | Render input. |
| `tui/src/views/devices_view.cpp` | `devicesLegend` gains `v=view` after `/=filter`. The title line reads `Devices · <viewName> view` instead of `Devices`. | The current view must be visible in the TUI as the combo shows it in the GUI (§9 parity); the legend lists only keys with a target. |
| `tui/src/EGM.md`, `tui/src/views/EGM.md` | Mention `v` and the title. | Contracts. |

### CLI

| File | Change | Why |
|---|---|---|
| `cli/src/cli.cpp` | `doDevicesList` accepts `--filter <text>` (missing value → `kUsage`) and `--view bus\|driver` (unknown value → `kUsage`, message names the accepted values). No flags → today's code path, unchanged. `--filter` without `--view`: same flat format, filtered with the same search text, still enumeration order. `--view`: header line `── <header> ──` then `"  " + label + "  [" + displayBus + "]  " + status + "  " + id` per row. No match → `noMatchText` on stdout, exit `kOk`; with `--json`, `[]`. Usage text: `list [--filter <text>] [--view bus\|driver] [--json]`. | CUJ 1 and CUJ 2 on the CLI; parity through the `core` module; no change for existing scripts. |
| `cli/src/EGM.md` | Document the flags. | Contracts. |

### Windows platform

| File | Change | Why |
|---|---|---|
| `platform/windows/include/devmgr/platform/windows/windows_device_facts.hpp` | `std::string parentInstanceId` on `DevnodeFacts`, empty when unknown. | Neutral fact for the mapper. |
| `platform/windows/src/cfgmgr_device_enumerator.cpp` | In `factsFor`: `CM_Get_Parent(&parent, devInst, 0)`, then `CM_Get_Device_ID_Size` and `CM_Get_Device_IDW`; on any non-`CR_SUCCESS`, leave `parentInstanceId` empty and continue. | Parent read; a failure never fails the device. |
| `platform/windows/src/windows_device_mapper.cpp` | `mapDevice`: when `parentInstanceId` is non-empty, `device.parent = deviceIdFor(parentInstanceId)`. `mapKnownOnlyByInstanceId` unchanged (no parent on removal). | Same identity scheme as every other id. |
| `scripts/check-native-keys.cmake` | Check only: confirm the new CfgMgr32 calls stay inside `cfgmgr_*.cpp` as the script requires; change nothing unless it fails. | The native-name boundary is enforced by this script. |
| `platform/windows/EGM.md` (and `src`/`include` ones if present) | Note the parent fact. | Contracts. |

### Tests

| File | Change | Why |
|---|---|---|
| `tests/unit/test_device_grouping.cpp` | **New.** Bus view matches today's order and labels for a fixed list, including a USB child with no suffix and an empty identity with no parentheses; search hits on modalias, driver, sysfs path, instance ID, parent name of a USB child; a parent name does **not** reach a PCI child; Driver view: interfaces under their own driver, composite device omitted, childless `usb` device kept under `usb`, `authorized=0` device kept, `usbccgp` handled the same, case-insensitive driver compare, `No driver` last, driver groups sorted case-insensitively; dangling `parent` ignored; child check uses the full list (filter that hides every child still omits the parent); Driver-only `— parent` suffix for qualifying children, including with an empty identity; no suffix when names match or on a PCI device under a bridge; `noMatchText` quoting. | Rules in B.2, all pure. |
| `tests/CMakeLists.txt` | Register `test_device_grouping.cpp`. | Build. |
| `tests/unit/test_device_list_vm.cpp` | Existing tests unchanged and passing (Bus view is the default and byte-identical). New: `setView(Driver)` rows; selection kept across a view switch; selection clamps when the selected parent is omitted; `nameForRow` stays the canonical name when the row carries the parent suffix; no-match row is a non-device row. | VM wiring. |
| `tests/unit/test_windows_device_mapper.cpp` | Parent set from `parentInstanceId`; empty → no parent; the derived id equals `deviceIdFor` of the parent's instance ID. | Mapper rule, runs on any host. |
| `cli/tests/test_cli.cpp` | No-flag output byte-identical to today; `--filter` flat; `--view bus` and `--view driver` human output; grouped JSON parses, `group` is a string, `No driver` present; `--filter` no match → sentence and exit 0, `[]` with `--json`; usage errors for missing `--filter` value and unknown `--view`; still no channel construction. | CLI contract and the `cli-inventory` invariants. |
| `gui/tests/test_main_window.cpp` | Combo exists in the Devices page with accessible name "Device view" and two items; switching changes the model's header rows. | GUI wiring. |
| `gui/tests/test_r6_parity.cpp` | Driver-view rows from `DeviceListModel` equal the TUI row strings for the same fake device set. | §9 parity on the new view. |
| `tui/tests/test_devices_view_render.cpp` | Title shows `Devices · Bus view` / `Devices · Driver view`; legend contains `v=view`. | Render contract. |
| `tests/fakes/fake_pal.hpp` | Only if needed: a helper to build a USB device with two interfaces (one `snd-usb-audio`, one `usbhid`) and a parent link. | Shared fixture for VM, CLI and parity tests. |

### Design verification and VM smoke

| File | Change | Why |
|---|---|---|
| `test/design/fixtures/devices.umockdev` | Give `1-1` (`Fixture Root Hub`) `DRIVER=usb`. Add its nested child `1-1:1.0` with `SUBSYSTEM=usb`, `DEVTYPE=usb_interface`, `DRIVER=usbhid`, a `MODALIAS`, and `ID_MODEL_FROM_DATABASE=Fixture HID Interface`. The mapper uses this fixture-owned name before any fallback. | The harness gets a child with a deterministic name distinct from its parent's. |
| `test/design/fixtures/README.md` | Add the sixth record and what it exercises. | The fixture's rationale lives here. |
| `test/design/test_fixtures.py` | Keep `names == EXPECTED_NAMES` and all other existing checks. Add `Fixture HID Interface` to `EXPECTED_NAMES`. In the existing `devices list --json` output without `--view`, locate the child by that name and assert its `identity` is `/sys/devices/pci0000:00/0000:00:14.0/usb1/1-1/1-1:1.0`, its `driver` is `usbhid`, and its `parent` equals the `id` of `Fixture Root Hub`. Use the existing fields; no JSON schema change. | Verify the mapped child and its public relationship, not just the device count. |
| `test/design/capture.py`, `test/design/assertions.py` | Add one captured state per declared size: Devices tab in Driver view (GUI via the combo, TUI via `v`). Assert both surfaces show the `usbhid` header and the same row text with the `— Fixture Root Hub` suffix. No existing Bus label assertions or snapshots need changing for the suffix. | `design-verification` spec: every surface at every declared size; parity on rendered text. |
| `test/vm/diag-views-smoke.sh` | **New.** In the VM, with a QEMU `usb-storage` device: `devmgr devices list --view driver` shows its interface under `usb-storage` and not its `usb_device` row; `--filter` with a substring of its modalias and of its sysfs path each print it; `--view driver --json` parses and has a string `group` on every element. Prints `DIAG-VIEWS VM SMOKE OK`. | Stage goal: a VM smoke per slice. |

### Docs and specs

| File | Change | Why |
|---|---|---|
| `docs/DESIGN.md` §5.1 | "bus group headers" → "group headers (bus or driver)"; add: the view selector sits with the filter, the current view is visible on both surfaces, a view switch keeps selection by identity. | Design guide is binding for `gui/**` and `tui/**`. |
| `openspec/changes/diag-views/` | **New change**: `proposal.md`, `design.md` (points to this document), `tasks.md`, and delta specs below. | Project workflow. |
| `…/specs/device-views/spec.md` | **New capability.** Search scope; Bus and Driver views; generic USB parent rule with the full-list child check; parent-name search in both views and label suffix only in Driver; `No driver` last; no-match sentence; same rules on GUI, TUI, CLI. | Home for rules that span three surfaces. |
| `…/specs/cli-inventory/spec.md` | MODIFIED "Inventory output is stable…": headers appear only with `--view`; both JSON shapes documented. ADDED: `--filter` and `--view` scenarios. | Changes the CLI's published output contract. |
| `…/specs/windows-device-inventory/spec.md` | ADDED scenario: a device's parent is reported when the OS reports one; a failed parent read does not drop the device. | Windows behaviour change. |
| `…/specs/tui-presentation/spec.md` | MODIFIED "Legend advertises only keys with a target": `v` on Devices. | Legend contract. |
| `docs/BACKLOG.md` | After the slice is archived: "Multi-view tree & deep attribute search" → Partial (Type view left). | Keep the backlog true. |

## B.4 Order of work

1.  `core` module and `test_device_grouping.cpp` (pure; no surface changes).
2.  `DeviceListVM` on the module; existing VM tests must pass unchanged before new ones are
    added.
3.  CLI flags and tests.
4.  GUI combo, TUI key and title, parity and render tests.
5.  Windows parent read, mapper test; owner Windows acceptance run.
6.  Design-harness fixture and Driver-view state; `docs/DESIGN.md` §5.1.
7.  VM smoke; OpenSpec deltas validated with `openspec validate diag-views --strict`.

## B.5 Verification

*   Host: `cmake --build build -j24 && ctest --test-dir build --output-on-failure`.
*   No-sdbus configuration builds and its tests pass (`build/nosdbus`), since the CLI and
    `core` change there too.
*   Format gate: `scripts/check-format.sh --container` before any push.
*   Container gate: rebuild the `unit` image first, then tidy and ctest.
*   Design harness: `test/design/run.sh`.
*   VM: `test/vm/diag-views-smoke.sh` prints `DIAG-VIEWS VM SMOKE OK`.
*   Windows: CI build plus the owner's acceptance run on real CfgMgr32 (Driver view shows a
    composite USB device's interfaces with its name; `devices show` prints `Parent:`).

## B.6 Risks

*   **Interface names on Linux.** Interfaces often share the parent's hwdb model name, in
    which case Driver needs no suffix. When the canonical names differ, the suffix gives
    the interface its parent's context in Driver.
*   **Windows composite names.** A composite parent's own name is often "USB Composite
    Device"; then the suffix adds little. The data is what Windows reports; no name is
    invented.
*   **Driver-group headers are raw driver names** (`HidUsb`, `snd-usb-audio`). They are the
    same strings the detail pane's Driver row already shows, so no platform mechanism name
    is introduced (`ui-accessibility`).

--------------------------------------------------------------------------------

*Drafted with EGM*
