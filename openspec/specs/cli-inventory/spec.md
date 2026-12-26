# cli-inventory Specification

## Purpose

Daemon-free, read-only device inventory commands. The CLI reads directly from the
platform enumerator, provides stable human and structured output, and preserves the
existing exit-code contract.

## Requirements

### Requirement: Inventory verbs read through the platform backend, never a helper
The command-line tool SHALL provide read-only inventory verbs that list devices and show one device's detail, obtaining them from the platform device enumerator directly. These verbs SHALL NOT require the privileged helper, a message bus, elevation, or any running service, and SHALL be available on every platform that implements device enumeration.

#### Scenario: Listing works with no helper present
- **WHEN** the list verb runs on a system where the privileged helper is not installed or not running
- **THEN** devices are listed successfully and the exit code indicates success

#### Scenario: Inventory verbs are available wherever enumeration is
- **WHEN** the tool is built for a platform whose capability descriptor reports device enumeration as implemented
- **THEN** the inventory verbs are present in the usage text and are dispatchable

### Requirement: The helper connection is established only when a verb needs it
The tool SHALL NOT establish a connection to the privileged helper in order to parse arguments, print usage, or run a verb that does not use the helper. The connection SHALL be established only on the path of a verb that requires it.

#### Scenario: Usage costs nothing
- **WHEN** the tool is invoked with no arguments, with an unknown verb, or with a help request on a system with no message bus
- **THEN** it prints usage or the unknown-command message and exits without attempting any connection

#### Scenario: Inventory costs nothing
- **WHEN** an inventory verb runs on a system with no message bus
- **THEN** it completes normally and no connection attempt is made

### Requirement: Inventory output is stable and machine-readable on request
Without `--view`, the list verb SHALL emit one device per line in the documented, column-stable human format on standard output in platform enumeration order, or a flat array of existing device objects when `--json` is given. Without `--filter` it SHALL retain the existing output bytes. Only with an explicit `--view` SHALL the list verb group the result. Human grouped output SHALL write `── <group> ──` on its own line, followed by `  <row label>  [<bus>]  <status>  <id>` for each device. Grouped JSON SHALL be an array of `{"group":"<label>","devices":[<device object>, ...]}` entries in the same group and device order; `group` is a string equal to the human heading, and each device object SHALL use the existing serialization without list label decoration. The show verb SHALL emit one device's fields, including its property map, in the same two forms as before. Diagnostics SHALL go to standard error and SHALL NOT be interleaved into either output form. The list usage text and CLI documentation SHALL describe both JSON shapes and opt-in grouping.

#### Scenario: Structured output parses
- **WHEN** either inventory verb runs with the structured-output flag
- **THEN** standard output is a single well-formed structured document containing only device data, and every diagnostic appears on standard error

#### Scenario: Human output is stable across runs
- **WHEN** the list verb runs twice with an unchanged device set
- **THEN** the two outputs are identical, including ordering

#### Scenario: Device presentation matches the graphical surfaces
- **WHEN** a device's name and bus are rendered by an inventory verb
- **THEN** they use the same shared presentation helpers the other surfaces use, so the name and bus casing match what those surfaces show for the same device

#### Scenario: Explicit view opts into groups without changing device objects
- **WHEN** `devices list --view bus` or `devices list --view driver` runs with and without `--json`
- **THEN** the requested view has the shared visible groups, row set and order; human output uses the shared list labels, while JSON has string group headings and unmodified device objects, not decorated names

#### Scenario: Duplicate heading does not merge distinct driver groups
- **WHEN** `devices list --view driver --json` includes a literal `No driver` driver and both absent and present-empty driver values
- **THEN** two distinct objects have `group` equal to `No driver`: the named group's device objects have `driver` set to `No driver`, and the last group's devices have `driver` absent or `""` as before

### Requirement: Inventory verbs reuse the published exit-code contract
The inventory verbs SHALL use the tool's existing exit codes and SHALL NOT introduce new ones: success on success, the usage code for malformed arguments, and the not-found code when the show verb's argument matches no device. The helper-unreachable and authorization-denied codes SHALL be unreachable for these verbs.

#### Scenario: Unmatched device reports not-found
- **WHEN** the show verb is given an identifier matching no present device
- **THEN** it exits with the not-found code and writes an explanatory line to standard error

#### Scenario: Helper-related codes cannot occur
- **WHEN** any inventory verb runs under any system condition
- **THEN** its exit code is never the helper-unreachable code and never the authorization-denied code

### Requirement: Enumeration failure is reported as a failure, not as an empty inventory
When the device enumerator itself fails, the list verb SHALL report the failure on standard error and exit with the failure code. It SHALL NOT print an empty list and exit successfully, because a caller scripting the tool cannot distinguish those outcomes.

#### Scenario: Enumeration error is distinguishable from no devices
- **WHEN** enumeration fails
- **THEN** the tool exits with the failure code and standard output contains no device list; and when enumeration succeeds with no devices, it exits with success and standard output contains an empty list

#### Scenario: Empty inventory and no visible match are different results
- **WHEN** a valid list invocation completes for an empty inventory, or for a nonempty inventory and a nonempty filter with no visible match after applying the chosen view or flat selection
- **THEN** human output is `(no devices)` followed by a newline in the first case and `No devices match "<text>"` followed by a newline in the second; both JSON forms return `[]` and a newline in either case, with success and empty standard error

### Requirement: List options explicitly select filtering and grouping
`devmgr devices list [--filter <text>] [--view bus|driver] [--json]` SHALL accept those separated options in any order after `list`. Only lowercase `bus` and `driver` SHALL be accepted. An explicitly empty filter SHALL match everything, and a nonempty filter SHALL be used as entered, without trimming. `--view` and `--filter` SHALL each be accepted at most once; each requires one following token that does not start with `-`. The existing idempotent `--json` and existing unexpected-argument error SHALL remain unchanged. The new options SHALL NOT alter parsing for any other command, require elevation, construct or connect a privileged channel, or require a running service.

#### Scenario: Flat filtering preserves legacy order and shape
- **WHEN** `devices list --filter <text>` runs with or without `--json`, but without `--view`
- **THEN** it emits the matching subsequence of the original enumeration in the original flat format, without sorting, grouping, label suffixes or parent omission; an empty filter produces the same output as no filter

#### Scenario: Missing and option-shaped values are rejected before reading
- **WHEN** `--view` or `--filter` has no following value, or the next token starts with `-`
- **THEN** the tool exits with the existing usage code, stdout is empty, and stderr is `devmgr: <option> needs a value` and a newline; it does not enumerate or construct a privileged channel

#### Scenario: Repeated new options are rejected, repeated JSON is not
- **WHEN** an otherwise valid list invocation repeats `--view` or `--filter`
- **THEN** the tool exits with the usage code, stdout is empty, and stderr is `devmgr: <option> may only be specified once` and a newline, before enumeration or channel construction; repeating only `--json` has the same effect as one `--json`

#### Scenario: Unknown view names are not silently accepted
- **WHEN** `--view` receives a token such as `Driver`, `type` or an empty token instead of `bus` or `driver`
- **THEN** the tool exits with the usage code, stdout is empty, and stderr is `devmgr: --view must be bus or driver` and a newline, before enumeration or channel construction
