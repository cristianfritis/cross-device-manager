## ADDED Requirements

### Requirement: Store I/O results are classified
Every read of a daemon-owned file (`state.json`, `HEAD`, snapshot files, captured `devmgr-*.conf` files) and every listing of their directories SHALL produce exactly one of: absent (the path does not exist), content (read in full), too large (over the limit for that file), or failed (any other error, including a path that is not a regular file and an error part-way through reading). Reads SHALL NOT block on a FIFO or device node. Only "absent" may be treated as "no data"; only content that fails validation may be called corrupt. Every write SHALL report not written, written and durable, or written but not confirmed durable.

#### Scenario: Error is not absence
- **WHEN** a daemon-owned file exists but `open` fails with an error other than "no such file"
- **THEN** the read is reported as failed, never as absent or empty

#### Scenario: Mid-read I/O error
- **WHEN** reading a daemon-owned file fails part-way with EIO
- **THEN** the read is reported as failed, and no partial content is used

#### Scenario: Special file in a store directory
- **WHEN** a FIFO occupies the path of a daemon-owned file
- **THEN** the read returns failed without blocking

### Requirement: No exception crosses a store or thread boundary
Serialization, parsing, and directory errors in the daemon's stores SHALL be returned as `Result` errors, never thrown to callers. The hotplug enforcement callback and the startup enforcement sweep SHALL catch every exception, log it, and continue, so a single bad event can neither terminate the daemon nor stop enforcement for other devices.

#### Scenario: Exception during hotplug enforcement
- **WHEN** an exception is thrown while enforcement handles a hotplug event
- **THEN** the exception is logged, the daemon keeps running, and the persisted entry is unchanged

### Requirement: Unloadable state stops the daemon
At startup the daemon SHALL load `state.json` before requesting its bus name. If the file is absent, the daemon starts with no recorded disables. If it cannot be read, exceeds 1 MiB, is not valid JSON, has the wrong shape, an entry that does not parse, or a `version` other than 1, the daemon SHALL log the path and the reason, leave the file byte-for-byte unchanged, create no `.bad-*` file, never own `org.devmgr.Manager1`, and exit with a non-zero status. `state.json` SHALL never be quarantined.

#### Scenario: Invalid state file
- **WHEN** `devmgrd` starts and `state.json` contains invalid JSON
- **THEN** it exits non-zero without owning its bus name, the log names the file and the reason, and the file is unchanged with no `.bad-*` sibling

#### Scenario: Unreadable state file
- **WHEN** `devmgrd` starts and `state.json` cannot be read because of its permissions
- **THEN** it exits non-zero, naming the file and "Permission denied", and the file is unchanged

### Requirement: Failure text names what failed
Every new store or capture refusal SHALL use the existing `Io` code with text naming the operation, the file or device, and the system error or validation reason. Bytes in names or device strings that are not valid UTF-8, and backslashes, SHALL be written as `\xNN`, so the text is always valid UTF-8 and two different names never produce the same text.

#### Scenario: File name with an invalid byte
- **WHEN** a capture fails on a file named `devmgr-<0xE9>.conf`
- **THEN** the error text contains `devmgr-\xe9.conf` and is valid UTF-8
