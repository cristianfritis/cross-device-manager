## Why

The Bus view is good for locating hardware by connection, but it cannot answer which devices a driver serves or find a device from a modalias, driver name, or platform path. Make those facts searchable and add an opt-in Driver view without changing the default Bus labels or the CLI's default output.

## What Changes

- Extend the existing case-insensitive device search with hardware ID, bound driver, platform identity (sysfs path or Windows instance ID), and an eligible USB child's parent name. Preserve the existing search matches.
- Keep Bus as the default with its existing labels and all device rows. Driver groups by the bound driver and omits composite USB parents when their interfaces carry the useful context. Only Driver adds ` — <parent name>` to qualifying child labels.
- Refine the umbrella design's Part B: in filtered Driver, retain a directly matching generic USB parent when no child matches; do not retain it alongside a matching child. Decide no-match from the visible result. Verify the new USB interface fixture by its exact mapped name, identity, driver and parent, not by a device count.
- Add a native `View` selector in the GUI, a list-focused `v` toggle in the TUI, and opt-in `--filter` / `--view` on `devmgr devices list`. Only an explicit `--view` opts into grouped JSON. Windows reads the existing parent field best effort; failure does not drop the device.

## Capabilities

### New Capabilities
- `device-views`: Shared read-only search, grouping, USB parent context, compatibility, and GUI/TUI collection behavior.

### Modified Capabilities
- `cli-inventory`: Opt-in filtering and grouped human/JSON output while preserving the flat output, exit codes and helper-free enumeration.
- `windows-device-inventory`: Best-effort native parent identity in the shared model.
- `tui-presentation`: Driver-only list label decoration, current-view title, and a focus-scoped shortcut with existing legend rules preserved.

## Impact

Pure core code will serve the CLI and the shared device-list ViewModel; Qt Widgets and FTXUI remain native adapters. The implementation also touches the Windows enumerator, focused tests, the design harness, and a disposable-guest smoke. It adds no write verb, privileged dependency, daemon or D-Bus change, or third-party dependency.

This is slice one of four: `diag-views` → `diag-hardware` → `diag-kmsg` → `diag-kmsg-follow`. Proposing can proceed now; implementing requires evidence that recovery slice 1b is closed in the production baseline. Hardware facts/warnings, kernel log contracts, live follow, Type grouping, and revisions to the umbrella document are outside this change.
