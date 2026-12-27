# Cross-Device Manager Native UI Design

**Status:** Canonical design direction
**Applies to:** `gui/**`, `tui/**`, and user-visible behavior originating in `app/**`
**Audience:** Human contributors and AI coding agents

This document is the source of truth for the product experience. Read it before
designing, implementing, or reviewing GUI or TUI work. Requirements use the
terms **must**, **should**, and **may** deliberately.

The GUI and TUI share workflows and semantics, not pixels. Qt must feel like a
well-made native desktop utility. FTXUI must feel like a first-class terminal
application. Neither surface should imitate a web dashboard or imitate the
other toolkit.

## 1. Product Register

Cross-Device Manager is an operational Linux system tool for inspecting devices,
drivers, and kernel modules and for performing privileged changes safely.

Users are administrators and technically confident desktop users. They scan
dense information, compare current state, and may work primarily from the
keyboard. A mistaken action can disconnect input hardware, affect the root
filesystem, or alter kernel state. The interface therefore values truth and
consequence awareness above novelty.

The intended character is:

- **Precise:** labels name the real object and operation.
- **Calm:** normal system state does not look urgent.
- **Technical:** useful Linux terminology is retained rather than hidden.
- **Trustworthy:** asynchronous work, refusals, and partial failures are visible.
- **Efficient:** repeated inspection and action require little navigation.
- **Quietly distinctive:** modern native structure with restrained terminal
  lineage, never a theatrical "hacker" theme.

The interface is a **product tool**, not a brand or marketing surface. Do not add
hero layouts, promotional copy, feature cards, onboarding carousels, or large
decorative titles.

## 2. Design Principles

### 2.1 System truth before decoration

Show the actual state, its source, and uncertainty. Distinguish `Disabled`,
`Unbound`, `Unavailable`, `Unknown`, and `Loading`; they are not visual aliases.
Never show success before the authoritative operation completes.

### 2.2 Consequences before confirmation

Guard checks happen before authentication. Confirmation text names the exact
device, driver, or module and explains persistence. Advanced one-shot operations
must be visibly different from persistent enable/disable behavior.

### 2.3 Overview first, detail on selection

Keep the established master-detail structure. Lists support scanning and
filtering; the detail pane explains the selected object. Do not turn every
property group into a card or open routine details in modal dialogs.

### 2.4 Stable geometry

Selection, loading text, status changes, and hover/focus states must not resize
the layout. Long identifiers and paths wrap, elide, or scroll within a bounded
region. They must never push actions off-screen or overlap adjacent content.

### 2.5 Native expression, shared semantics

Use Qt Widgets and the active desktop style in the GUI. Use FTXUI components and
terminal conventions in the TUI. Share terminology, ordering, severity, guard
wording, and task state through the existing ViewModels and events.

### 2.6 Restraint is a feature

One strong focus treatment, one accent family, and semantic status colors are
enough. Borders, icons, color, weight, and motion each need a functional reason.

## 3. Experience Architecture

The primary navigation contains four peer views:

1. **Devices** - collapsible device tree (Bus, Type, Connection, or Driver view)
   with category icons, status markers, item counts, search match count,
   structured collapsible details, and device/driver actions.
2. **Modules** - security posture, multi-column loaded-module table (Name,
   Signed, Ref, Size, Used by), filter with match count, structured details,
   and load/unload actions.
3. **Updates** - grouped update tree separating Available updates, Installed
   firmware, and DKMS modules with metadata freshness, risk, and verification
   details, availability and request banners, and local-cab install.
4. **Snapshots** - configuration snapshot list and history chain with explicit
   disconnected vs empty-store states and configuration-only scope note, filter,
   structured details, diff, restore preview, and recovery guidance.

Each view follows the same reading order:

1. View identity and available commands.
2. Security or availability context full-width when relevant.
3. Filter and collection.
4. Selected-object details.
5. Current task or system status.

Do not introduce a dashboard ahead of these views. Device, module, update, and
snapshot management are the primary experience, not destinations hidden behind a
home screen.

### 3.1 Desktop composition

- Use a tab bar for **Devices**, **Modules**, **Updates**, and **Snapshots**.
- Place each tab's non-dismissible availability banner full-width above its
  splitter when relevant, keeping its `Details` diagnostic disclosure reachable
  in tab order ahead of the filter and list.
- Use a non-collapsible horizontal splitter per tab: collection on the left,
  structured details on the right, preserving manual user resizing.
- Size initial splitter proportions to fit each tab's content (near 35/65 on
  **Devices**; wider font-metric-derived collection panes on tabular views).
- Keep global and contextual actions in one stable toolbar region; keep
  read-only copy actions contextual (`Copy device identity`, `Copy value` /
  `Ctrl+C`) rather than on the toolbar.
- Keep transient task feedback in the status bar; use a dialog only when the
  user must decide or a critical failure requires acknowledgement.

Target a comfortable layout at `1024x640`. The GUI should remain usable at
`800x520`: labels may wrap and secondary metadata may elide, but primary
actions, selection, and status must remain reachable.

### 3.2 Terminal composition

- At `80x24` and above, keep both the collection pane and the detail pane
  visible side by side (no single-pane switching mode). Derive left-pane width
  from the live terminal width so narrower terminals yield width to the detail
  pane rather than starving it.
- Below 80 columns or 24 rows, show a concise minimum-size message while keeping
  quit and resize behavior available.
- Keep the legend and status/prompt line at stable screen edges, each one row
  high.
- Keep collection rows horizontally stationary with right-elision on exact
  terminal display-cell boundaries; recover complete names, parent context, and
  detail values via cell-width-aware wrapping and vertical scrolling in the
  detail pane (`Tab` to cycle focus, `Esc` to return to the list).

Do not assume a fixed 72-column module pane without a narrower fallback. A
terminal resize must not crash, overlap controls, or place content outside the
screen.

## 4. Visual Language

The visual direction is a modern Linux instrument panel with a restrained
terminal echo: crisp separators, compact data, strong selection, and sparing
signal colors. It is not retro pixel art, cyberpunk, or a fake CRT.

### 4.1 Color roles

Colors are semantic roles, not decoration. The application must remain legible
with the desktop palette or terminal theme chosen by the user.

| Role | Light reference | Dark reference | Use |
| --- | --- | --- | --- |
| Canvas | `#F4F6F4` | `#111518` | Window or terminal background |
| Surface | `#FFFFFF` | `#181E22` | Primary panes |
| Raised surface | `#E9EEEB` | `#222A2F` | Inputs, active tool regions |
| Border | `#BCC7C2` | `#3A464C` | Structural separation |
| Primary text | `#17201D` | `#EDF3F1` | Labels and values |
| Muted text | `#5D6A65` | `#A5B1AD` | Secondary metadata |
| Accent | `#0B6F66` | `#61C7B5` | Focus and current selection |
| Accent surface | `#D6ECE7` | `#214E4A` | Selected row background |
| Nominal | `#46705A` | `#8FB79C` | Verified normal, resting state |
| Success | `#267A46` | `#73C991` | Completed operation, reported as a task outcome |
| Warning | `#8A5B00` | `#E8B35C` | Risk, suspended enforcement |
| Danger | `#B4232A` | `#F06A6A` | Failure or destructive consequence |
| Information | `#245FA8` | `#74A7E8` | Neutral security or task information |

Nominal is the resting state of a row that has been checked and found normal: an
enabled device, a signed module, an up-to-date component, a healthy snapshot. It
is a quieter affirmative than Success, which reports an operation the user just
performed and belongs on the status line rather than on a list row. Its GUI
reference values are reserved: no GUI surface colors list rows by state today.

These values are reference targets, not permission to replace the native Qt
style with a global stylesheet. Prefer `QPalette`, `QStyle`, theme icons, and
semantic widget properties. Support light, dark, and high-contrast system
palettes. Normal text should meet a `4.5:1` contrast ratio; large text,
meaningful icons, focus rings, and state boundaries should meet `3:1`.

For the TUI:

- Default to the terminal's foreground and background.
- Map accent to cyan/teal, nominal/active resting state to the terminal's
  default foreground (never dim green for merely active hardware), success to
  green, warning to yellow, danger to red, and information to blue when
  `ColorCapability::Ansi16` is active.
- Display a concise marker legend explaining `#` (essential), `~` (in-use),
  `●`/`*` (active), `○`/`o` (disabled), and `!` (error), and allow live pane
  width adjustment (`[` / `]` / `=`).
- Decouple color capability (`Ansi16` / `None`) from glyph capability
  (`Unicode` / `Ascii`): `NO_COLOR` and `--no-color` disable color only without
  changing the glyph tier (preserving byte-identical text within a glyph tier);
  `TERM=linux` resolves `Ansi16 + Ascii`; `TERM=dumb` and `--ascii` resolve
  `None + Ascii`; standard `Unicode` chrome defaults only on interactive UTF-8
  terminals matching a conservative graphical-terminal allowlist (with
  `--unicode` opt-in where compatible).
- Pair every color with text, weight, reverse video, a focus marker, or another
  non-color signal.
- Do not emit hand-written ANSI sequences or require a true-color terminal.

### 4.2 Typography

The GUI uses the platform UI font intentionally. A native system utility should
not bundle a web font merely to appear designed.

- Use the default UI font for controls, labels, and prose.
- Use the system fixed-width font for module rows, IDs, paths, addresses, and
  other values where character alignment improves scanning.
- Create hierarchy with weight, spacing, and grouping before increasing size.
- View titles may be one step above body text; pane and card-scale display type
  is not appropriate.
- Never use condensed display faces, all-caps paragraphs, or negative letter
  spacing.

The TUI does not control the user's font. Alignment must work in ordinary
monospace terminals and must not depend on icon fonts, emoji width, or ligatures.

### 4.3 Spacing and shape

Use a `4 px` desktop spacing base with `4`, `8`, `12`, `16`, and `24 px` steps.
Prefer native `QStyle` metrics where they differ. Controls in the same task
group are closer than separate groups.

- Pane boundaries may use a one-pixel separator or the native splitter handle.
- Inputs and buttons should use the platform radius; custom surfaces must not
  exceed `6 px` radius.
- Do not place cards inside cards.
- Do not float whole page sections in decorative containers.
- Avoid shadows except where the platform style uses them for menus/dialogs.

In the TUI, one cell is the spacing unit. Use blank rows sparingly. Borders
separate major interactive regions, not every value or line.

### 4.4 Icons

- Prefer desktop theme icons through `QIcon::fromTheme`, with a `QStyle`
  standard-icon fallback where one exists.
- Pair toolbar icons with short text until the command is universally
  recognizable in this product.
- Keep destructive and advanced commands text-labeled.
- Do not draw one-off SVG icons or place every heading beside a rounded icon
  tile.
- In the TUI, use words and ordinary characters. Do not require Nerd Fonts or
  emoji.

### 4.5 Motion

Motion is optional and never carries meaning alone. Native focus, menu, and
dialog transitions are sufficient. Any custom transition should complete in
`120-180 ms`, avoid bounce/elastic easing, and honor reduced-motion settings.
The TUI should animate only an actual in-progress task indicator, not idle
decoration.

## 5. Components and Interaction

### 5.1 Collections

- Keep group headers (bus, type, connection, or driver) collapsible with native
  category icons and item counts, and non-selectable as devices. Devices starts
  in the Bus view each session and offers Type, Connection, and Driver views
  through the shared ViewModel, showing a live search match count.
- Preserve selection by stable identity across refresh, view switching, and
  filtering; when a selected device disappears, fall back to a nearby visible
  device row rather than a header or feedback message.
- Use one unmistakable selected-row treatment that remains visible when focus
  moves to the details pane.
- Give keyboard focus a separate visible treatment from selection.
- Empty collection text belongs inside the collection region, not in a dialog.
- Filtering must be incremental and case-insensitive. Show `No devices match
  "..."` or `No modules match "..."`, with a direct way to clear the filter.

Module columns follow this priority when space is constrained:

1. Name
2. Signed state
3. Reference count
4. Size
5. Used by

Drop or move lower-priority fields to details instead of making every column
unreadable.

### 5.2 Details

Details are read-only key/value information grouped by meaning under a
prominent header (object name + status/category badges) with collapsible
sections (keeping `Advanced & identifiers` — sysfs paths, modalias/hardware IDs,
and internal IDs — collapsed by default yet copyable):

- Identity
- Current state
- Connection and sysfs
- Driver
- Security and signature
- Dependencies and holders
- Advanced properties

Use sentence-case group labels. Keep labels stable in a narrow column and allow
values to wrap or horizontally scroll. Paths, IDs, and module names should be
selectable/copyable in the GUI when practical. The TUI must expose the complete
value without relying on a truncated list cell.

When nothing is selected, explain the next action in one sentence:
`Select a device to inspect its properties.` or
`Select a module to inspect its properties.`

Device presentation cosmetics **must** stay consistent across every surface. Bus
names render through one shared `core::displayBus()` helper — acronyms
upper-cased (`USB`, `PCI`), proper nouns title-cased (`Platform`, `Virtio`,
`Other`) — so a list header, a detail row, and status prose never disagree on
casing. Status prose may lower-case that one token for sentence flow, but it
derives from the same helper rather than a second ad-hoc conversion. Detail rows
use a fixed-width label column so every value starts in the same place and no
value abuts its colon.

**Per-device detail fields come from one shared vocabulary.** Platform backends
read wildly different property stores — udev keys on Linux, the property store
on Windows — and none of those key names may reach a surface. `core` owns a
closed set of detail fields, one product-facing label each and a fixed display
order; each backend maps its native keys into that set inside its own directory.
Surfaces render whatever fields are present, in the shared order, under the
shared labels, and **must** author no label of their own and no platform-specific
row. A field the backend did not supply is **absent**, not blank: an omitted row
says "not reported", where an empty one says "reported as nothing".

Two consequences worth stating outright. A native platform property name never
appears on screen or in machine-readable output — not as a label, not as a field
identifier. And device **status** is not one of these fields: it travels in the
shared model's status value and is coloured by the shared role mapping, so no
platform can introduce a second, differently-worded notion of state.

### 5.3 Toolbar and commands

Order commands by frequency and consequence:

1. Refresh
2. Persistent device enable/disable
3. Additive load/bind commands
4. Destructive unload/unbind commands
5. Advanced commands

Use separators between these groups. Do not color every toolbar action. Danger
color is reserved for an imminent destructive consequence or a failed result,
not for ordinary navigation.

Disabled actions must explain why through a tooltip in Qt and contextual status
text in FTXUI. Hiding an unavailable action is appropriate only when it cannot
apply to the current object type; safety refusals remain visible and explained.

**Inapplicable hides, unavailable disables.** These are two different states and
they **must** read differently:

- **Platform inapplicability** — the running platform has no such capability at
  all, so the verb can never succeed here. The verb is **hidden**, along with
  any separator that would be orphaned by its absence. A permanently disabled
  control is an unkept promise: it invites a click that will never work.
- **Runtime unavailability** — the platform has the capability but the backing
  service is not answering right now (a stopped helper, a daemon that is not
  running). The verb stays **visible and disabled**, and explains why, because
  the situation is recoverable and the user may be able to fix it.

The distinction lives here, once, so no surface re-derives it. Both cases also
carry the shared unavailability sentence for their kind — `unsupported` at
information severity, `unreachable` at warning severity — which is what tells a
user whether they are looking at something to fix or something that is simply
not part of this platform.

An ellipsis is used only when a command opens a dialog or prompt requiring more
input: `Load module...`, `Bind driver...`. Immediate commands do not use one.

### 5.4 Confirmation

Confirm operations that remove availability or bindings. The prompt must name
the target and distinguish persistent from one-shot behavior.

Preferred patterns:

- `Disable "{device}"? It will remain disabled after reconnecting.`
- `Enable "{device}"?`
- `Unbind "{driver}" from "{device}"? This is not persistent.`
- `Unload "{module}"? Devices using it may stop working.`

The primary button repeats the verb (`Disable`, `Unbind`, `Unload`), not `OK`.
The safer cancel action receives initial focus for destructive operations.
Do not request authentication for an operation already refused by a guard.

### 5.5 Security posture

Secure Boot and kernel lockdown form a compact informational banner on the
Modules view. Normal enabled security is not an error. Escalate to warning only
when it explains a blocked or likely-to-fail operation.

Use explicit text, for example:

`Secure Boot on | Lockdown: integrity | Unsigned modules may be rejected`

Do not use a large red alert for steady-state security configuration.

### 5.6 Destructive-restore preview

Restoring a snapshot **must** open a preview before it runs, not a bare yes/no
confirm. The preview names the snapshot and shows what a restore would change
against the current live state, the selected/current/last-good markers, and a
partial-convergence note when a restore cannot fully converge. The primary
button repeats the verb (`Restore`); the safer cancel keeps initial focus.

The preview's diff is an authoritative round trip, so it **must** be fetched
asynchronously and shown only once it lands — the modal must never rewrite its
own content under the user, and neither UI thread may block on the fetch. While
the fetch is in flight, block a duplicate submission and show the shared loading
text; a failed fetch shows the shared unavailable text rather than a stale diff.
When a restore does not fully converge, durable recovery guidance (the failed
items, the safety snapshot id, and the exact CLI recovery command) **must**
remain visible after the transient status clears — it is not a status message.

| Concept | Qt expression | FTXUI expression |
| --- | --- | --- |
| Restore preview | Modal dialog opened on diff-ready | Modal pane replacing the list |
| Recovery guidance | Persistent label under the panes | Bordered block below the list |

## 6. State Model

Every new workflow must deliberately handle the following states on both
surfaces. Do not implement only the populated success case.

| State | Required presentation |
| --- | --- |
| Initial loading | Keep layout stable; show what is being loaded |
| Refreshing with prior data | Retain prior data and indicate refresh in progress |
| Empty system result | `No supported devices found` or `No modules loaded` |
| No filter matches | Name the filter and offer a clear-filter action |
| No selection | One-line instruction in the details pane |
| Background enrichment | Show `Checking...` or `Unknown`, never a false unsigned result |
| Operation in progress | Disable duplicate submission; identify the target and verb |
| Success | Update authoritative state, then show a concise transient message |
| Guard refusal | Keep the action visible; show the exact safety reason |
| Validation error | Keep entered text when safe and identify the accepted format |
| Partial failure | Keep valid prior data and identify what could not be refreshed |
| Daemon unavailable | Reads remain usable; mutation controls explain unavailability |
| Stale daemon API | State the required API/restart action without generic failure text |
| Enforcement suspended | Warning state with reason; do not display ordinary Disabled |
| Fatal view failure | Stable error region with retry/refresh, not an empty window |

Status messages use sentence case, a concrete subject, and no celebratory copy:

- `Refreshed 18 devices.`
- `Disabled Logitech USB Receiver.`
- `Cannot unload xhci_hcd: used by the only keyboard.`
- `Could not refresh devices; showing the previous result.`

Do not report raw exceptions, errno values, D-Bus names, or filesystem paths as
the only explanation. Preserve diagnostic detail for logs and expose it in an
expandable details region when useful.

### 6.1 Shared state wording

List and detail state text originates in the ViewModels so both surfaces render
the same words; neither frontend invents its own. When any string changes,
change it once in the VM. The current shared list strings:

| View | Empty system result | No filter match |
| --- | --- | --- |
| Devices | `(no devices)` | `No devices match "<filter>"` |
| Modules | `(no modules)` | `(no matches)` |
| Updates | `(no updates available)` | — (no filter) |
| Snapshots | `(no snapshots)` | `No snapshots match "<filter>"` |

An empty-result string asserts that the query ran. It is therefore withheld
while a source feeding the view is unreachable, and before the sources have
reported at all — the Updates view shows `(checking for updates)` until every
provider has answered, and shows the source's own note instead of an empty
result when one could not be reached. The current shared source-unavailable
sentences:

| Source | State | Sentence |
| --- | --- | --- |
| Device service (`devmgrd`) | unreachable | `Device service unavailable — showing read-only system state.` |
| Device service (`devmgrd`) | degraded | `Device service state store degraded — repair state.json and restart.` |
| Firmware updates (`fwupd`) | unreachable | `Firmware updates unavailable — the fwupd service is not responding.` |
| DKMS status | absent | `DKMS status unavailable — DKMS is not installed on this system.` |

These are resolved from the backend's identity and an unavailability kind, never
from the error text, so a D-Bus name, errno value, or filesystem path cannot
reach the sentence. The raw text stays a diagnostic: logged once per state
transition, and revealed on request (GUI `Details`, TUI `i`).

The sentence appears on every view its backend feeds, from one shared accessor:
`devmgrd` on Devices, Modules and Snapshots, the update providers on Updates. A
verb the unavailable backend serves stays visible and disabled, and its reason is
that same sentence rather than a separately authored one (§5.3). When only part
of a refresh could not be read, the view keeps the data it has and names what it
could not refresh — `Could not refresh devices; showing the previous result.`

Other shared state text: an unselected device detail reads `(no device
selected)`; a snapshot whose payload cannot be diffed reports `Differences are
unavailable for this snapshot.`; daemon-unavailable and guard refusals surface
through the shared status line, never as a blank list. Loading is the initial
synchronous populate, so the first frame is never empty.

## 7. GUI Rules: Qt 6 Widgets

- Preserve Qt Widgets and model/view. Do not introduce QML or a web view for
  visual polish.
- Prefer native widgets, `QPalette`, `QStyle` metrics, and semantic properties.
  Avoid a monolithic QSS theme that replaces platform behavior.
- Keep all widget access on the GUI thread and all I/O off it.
- Keep ViewModels as the source of truth; Qt models and selection models mirror
  them.
- Use `QAbstractItemView` behavior for keyboard selection, scrolling, and focus
  rather than custom event handling where native behavior suffices.
- Set accessible names/descriptions for icon-only controls, unusual fields,
  status indicators, and custom views.
- Use logical pixels and layouts; never position controls with fixed screen
  coordinates.
- Verify at 100%, 125%, and 200% scale. Text and icons must not clip.
- Long-running actions disable only conflicting controls; inspection and
  cancellation remain available where the operation supports them.
- Use modal dialogs only for confirmation or required input. Routine success
  belongs in the status bar.

## 8. TUI Rules: FTXUI

- Use FTXUI components and decorators; never build presentation with embedded
  ANSI escape strings.
- Every workflow must be complete from the keyboard. Mouse support supplements
  it.
- Show current shortcuts in one contextual header or footer. Do not repeat the
  same shortcut legend in multiple borders.
- Distinguish focus, selection, disabled state, warning, and error without
  relying on color alone.
- Prompts are modal within the TUI: swallow unrelated input, support Escape,
  validate before submission, and restore focus afterward.
- Keep rendering pure and cheap. No sysfs, libkmod, D-Bus, or filesystem work
  occurs during `Render()`.
- Cache derived detail content and invalidate it on selection/model changes.
- Compute widths from the current terminal size using display-cell width (never
  raw byte lengths or glyph counts). Fixed widths require a tested compact
  fallback.
- Restore the terminal cleanly after normal exit and exceptions.
- Avoid Nerd Font/PUA icons, emoji, and ambiguous-width Unicode. Centralize UI
  chrome punctuation, borders, and status glyphs into standard Unicode and pure
  ASCII sets; ASCII mode degrades UI chrome only and never transliterates actual
  device names, identifiers, paths, or domain values.

## 9. Cross-Surface Parity

Parity means the user receives the same facts, choices, consequences, and
wording. It does not mean forcing identical controls or geometry.

| Concept | Qt expression | FTXUI expression |
| --- | --- | --- |
| Primary navigation | Tabs | `m` view toggle or tab control |
| Filter | Search line edit | Focusable input |
| Selection | Native selected row | Menu selection plus focus marker |
| Details | Read-only key/value view | Bounded detail pane |
| Task feedback | Status bar | Persistent bottom status line |
| Required input | Native input dialog | Modal inline prompt |
| Confirmation | Named native dialog buttons | Modal verb/cancel prompt |
| Disabled action reason | Disabled action plus tooltip/status | Key remains documented; status explains refusal |
| Background loading | Stable placeholder/progress state | Stable text/spinner state |

The following are invariants:

- Visible nouns and verbs match between surfaces.
- Detail fields have the same ordering unless terminal width requires a subset;
  omitted list data remains available in terminal details.
- Safety and daemon refusal wording originates from shared application state.
- Filtering, grouping, identity-preserving selection, and task completion remain
  ViewModel behavior rather than duplicated toolkit logic.
- A feature is not complete until both surfaces support it or the design spec
  explicitly declares a temporary exception.

## 10. Accessibility and Input

- All text and meaningful controls must meet the contrast targets in section 4.
- Never communicate state by color alone.
- The GUI tab order follows visual reading order and does not trap focus.
- Standard desktop shortcuts and navigation continue to work in native views.
- Focus remains visible at all times for keyboard users.
- Destructive actions are not placed adjacent without spacing to common benign
  actions when an accidental click is plausible.
- Text scales with the desktop or terminal configuration; do not force a tiny
  font to fit more rows.
- Dynamic status changes should be exposed to accessibility APIs where Qt
  support permits, without repeatedly interrupting the user.
- TUI commands use ordinary keys and always provide a discoverable way to quit,
  cancel, return, and clear a filter.

### 10.1 Keyboard, shortcuts, and layout minimums

- The GUI provides keyboard shortcuts for tab switching (`Ctrl+1`…`Ctrl+4`) and
  the per-view primary verbs (`F5` refresh, `Ctrl+E` enable/disable, `Ctrl+L`
  load module, `Ctrl+N` create snapshot). Verb shortcuts are gated to their tab,
  so a shortcut fired off-tab is inert rather than acting on a hidden view.
- Every focusable list, tree, and filter carries an accessible name; toolbar
  actions carry their visible text as their name. Icon-only or ambiguous
  controls are not permitted without an accessible name.
- Tab order per page follows the visual reading order: filter, then the Devices
  view selector (`Device view`) where present, then list, then detail.
- The GUI enforces a minimum window size of `800x520` (§3.1) so primary controls
  can never be squeezed off-screen. The TUI shows a concise minimum-size message
  below `80x24` (§3.2), keeping quit and resize live.
- List rows elide long values (`ElideRight`, no wrap); the full value is always
  reachable in the detail pane, which renders the ViewModel's complete lines.

## 11. Anti-Patterns

Do not introduce:

- Web-dashboard layouts, landing-page composition, or a grid of summary cards.
- Cards nested inside cards or borders around every property.
- Purple/blue gradients, gradient text, glassmorphism, glow, or decorative
  background blobs.
- A one-note teal or blue palette; semantic warning, danger, success, and
  information roles remain distinct.
- Oversized headings inside compact panes.
- Rounded rectangles with text where a native icon/control is clearer.
- Cyberpunk neon, fake scanlines, CRT curvature, glitch effects, pixel fonts,
  or terminal decoration that competes with system data.
- A forced dark theme, hard-coded pure black/white surfaces, or assumptions
  about terminal background color.
- Low-contrast muted text or gray text on colored status surfaces.
- Color-only signed/unsigned, enabled/disabled, or success/failure states.
- Hidden safety refusals, generic `Operation failed` messages, or success before
  authoritative completion.
- Blocking I/O on either UI thread.
- GUI/TUI-specific business rules, guard wording, filtering, or identity logic.
- New font, icon, animation, or styling dependencies without a demonstrated
  product need and build/distribution review.

## 12. Validation

Visual quality is a behavior to test, not a final decoration pass.

### 12.1 Automated checks

GUI changes should add focused offscreen tests where applicable for:

- Action enablement, refusal reasons, and confirmation text.
- Model selection and focus behavior across reset/filter operations.
- Empty, loading, unavailable, and error states.
- Accessible names and keyboard reachability.
- No clipped primary controls at the minimum supported window size.

TUI changes should render components to fixed FTXUI screens and verify:

- `120x32`, `100x28`, and `80x24` layouts.
- No row exceeds screen width and no content writes outside screen bounds.
- Focus/selection markers and non-color status labels.
- Empty, loading, prompt, confirmation, refusal, and failure states.
- Resize and modal cancellation behavior.

Prefer structural assertions and small text/layout snapshots over brittle
full-window pixel comparisons tied to one desktop style.

### 12.2 Running-application checks

The checks in 12.1 render a view in isolation. They cannot see a legend that is
cut off by a real terminal, a note that one surface shows and the other omits,
or a control that is present in the widget tree but not on screen — the class of
defect the 2026-07-27 matrix found by hand. The design-verification harness
(`test/design/`, run by `docker compose -f test/docker-compose.yml run --rm
design`) covers that gap by driving the built `devmgr-gui` and `devmgr-tui`.

It sweeps every view at every size in 12.1 and 12.3, in a degraded and a healthy
backend posture, and asserts:

- Cross-surface parity on rendered text: a sentence or verb one surface shows
  and the other omits fails.
- Every shortcut a legend advertises at the widest terminal is still advertised
  at the narrowest. The legend gives up typography, never a shortcut.
- Accessible names on every focusable list, tree, filter and toolbar action.
- A verb belonging to an inactive tab is **hidden**, not merely disabled —
  evaluated on showing state, because hidden actions remain in the
  accessibility tree.
- A long value elided in a list row is present in full in the detail pane.
- Status text is identical with and without colour.
- No primary control extends outside the window at the minimum size.

Backends and devices are fixtures, not the host's: the device set is an
`umockdev` record and the fwupd service is a double, so results are the same on
every machine.

This tier is **additive**. It does not replace 12.1, and it does not replace the
manual matrix below — a green harness run is not grounds to skip 12.3.

### 12.3 Manual matrix

The harness covers the mechanical rows. These remain human judgement, and a
visual change is not complete until they are inspected:

- GUI: light, dark, and a high-contrast palette. *(Not automatable: the
  accessibility tree carries no colour, and 12.1 forbids asserting on pixels.)*
- GUI: 100%, 125%, and 200% display scale. *(Not automated: the failure mode is
  visual crowding, not a missing element.)*
- TUI: true color and 256 color. *(Monochrome is automated in 12.2.)*
- Both: keyboard-only Devices and Modules workflows. *(The harness drives by
  accessibility action, not key events, so it does not exercise a keyboard
  path.)*
- Both: no matches, guard refusal, delayed signature lookup, and operation
  failure. *(No posture drives these yet.)*

Automated in 12.2, and no longer requiring a manual pass: `1024x640` and
`800x520` windows; the `120x32`, `100x28` and `80x24` terminals; monochrome
rendering; long device names and long paths; no selection; and daemon down.

The Impeccable browser detector and live mode are not validation for this
project: they inspect web markup and CSS, not C++ Qt Widgets or FTXUI output.

## 13. AI Agent Contract

Before changing a user interface, an AI agent must:

1. Read this document and the relevant ViewModel/controller path.
2. Identify the affected states from section 6.
3. Check the corresponding behavior in the other frontend.
4. State whether the change preserves parity or introduces a documented
   temporary exception.
5. Reuse the native toolkit and current architecture before adding an
   abstraction or dependency.

While implementing, an agent must:

- Keep the change scoped to the requested workflow.
- Preserve `app/` and `core/` toolkit independence.
- Use the shared vocabulary and semantic roles in this document.
- Implement real controls and states, not a static visual mockup.
- Add focused behavior/layout coverage proportional to the change.
- Avoid unrelated redesign and generated metadata churn.

Before finishing, an agent must report:

- Which shared states and both surfaces were considered.
- What executable checks ran.
- Which manual visual checks remain and why they could not be automated.

## 14. Design Review Checklist

- [ ] The result reads as a native system utility, not a web page.
- [ ] Device and module facts remain the dominant visual signal.
- [ ] Normal, selected, focused, disabled, loading, warning, and error states
      are distinct without color alone.
- [ ] Dangerous and advanced operations explain consequence and persistence.
- [ ] Qt and FTXUI use native patterns while preserving shared semantics.
- [ ] Long text, minimum sizes, scaling, and terminal resizing do not overlap or
      hide controls.
- [ ] Keyboard-only operation is complete and focus is visible.
- [ ] Empty, partial, unavailable, refusal, and failure states are handled.
- [ ] No blocking work entered a UI/render thread.
- [ ] No new AI-design anti-pattern from section 11 was introduced.
- [ ] Focused automated checks pass and remaining manual checks are named.

## 15. Provenance

This guide adapts useful general principles from the Impeccable design skill -
explicit product context, deliberate hierarchy, complete states, restrained
motion, accessibility, and rejection of generic AI-generated visual patterns -
for this repository's native C++ architecture. Web-only rules, browser live
mode, CSS detectors, mobile platform assumptions, and bundled web typography
are intentionally excluded.

The implementation constraints and parity requirements come from the existing
Phase 1, Phase 3, and Phase 5 design specifications under
`docs/superpowers/specs/`.
