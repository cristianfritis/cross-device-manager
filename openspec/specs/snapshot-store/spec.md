# snapshot-store Specification

## Purpose

On-disk snapshot store: JSON file format v1, content-hash identity and integrity quarantine, atomic write discipline, linear parent-chain history with HEAD, pruning policy, and hash-dedupe.

## Requirements

### Requirement: Snapshot file format v1
A snapshot SHALL be a single JSON document with fields: `formatVersion` (integer, 1), `id` (lowercase hex SHA-256 of the canonical serialized `payload`), `parent` (id of the previous snapshot, or null for the first), `createdAtUtc` (Unix seconds), `trigger` (`"manual"` or `"auto"`), `reason` (object: `verb`, `subject` — for `auto`: the triggering IPC verb and its subject; for `manual`: `verb` empty, `subject` = the user-provided label, possibly empty), and `payload`. The `payload` SHALL capture all devmgr-owned state: the full `state.json` entry list (these entries already carry the disable mechanism, including driver unbind/override state) and the content of every devmgr-written modprobe.d file. Readers MUST reject documents whose `formatVersion` is greater than the highest version they know.

`formatVersion` SHALL be compared without narrowing: any integer greater than the known version, including unsigned values above the signed 64-bit range, is a newer format; an integer below 1, a non-integer number, or a non-number is invalid content. The store SHALL apply one size limit (1 MiB, the daemon's `kJsonMaxBytes`) to the serialized document both when writing and when reading: a document over the limit MUST NOT be written, and an existing file over the limit is never parsed.

#### Scenario: Round-trip fidelity
- **WHEN** a snapshot is created from current daemon state and read back
- **THEN** the parsed payload compares equal to the state captured at creation time

#### Scenario: Unknown future version
- **WHEN** a snapshot file with `formatVersion: 2` is present in the store directory
- **THEN** the store lists it as unsupported and MUST NOT attempt restore from it or delete it

#### Scenario: Version that would truncate
- **WHEN** a snapshot file has `formatVersion: 4294967297` or `18446744073709551615`
- **THEN** the store treats it as a newer format: listed as unsupported, never restored, file untouched

#### Scenario: Invalid version value
- **WHEN** a snapshot file has `formatVersion` of `0`, `-1`, `1.5`, or `"1"`
- **THEN** the content is invalid and the file is quarantined as corrupt

#### Scenario: Oversized payload refused before writing
- **WHEN** a snapshot is requested whose serialized document would exceed 1 MiB
- **THEN** the request fails with Io naming the size and the limit, and no file and no HEAD change are written

### Requirement: Content-hash identity and integrity check
The snapshot `id` SHALL be the SHA-256 of the canonical payload serialization. On every read, the store SHALL recompute the hash; on mismatch the file SHALL be quarantined (renamed to `<name>.bad-<timestamp>` in place) and surfaced as corrupt in listings. Evidence MUST never be silently deleted.

Only bytes that were read in full and then failed validation (not JSON, wrong shape, invalid version, hash mismatch) MAY be quarantined. A file that is absent is "no such snapshot". A file that cannot be read (any error other than "no such file", or not a regular file) or that exceeds the size limit SHALL be left untouched, reported by `read` as Io naming the file and the reason, and listed with the `unsupported` health value. A quarantine whose rename fails SHALL be reported as an error, never as done. Listings SHALL show one row per id: a readable or unreadable `<id>.json` hides `.bad-*` files of the same id, and several `.bad-*` files of one id produce one corrupt row. A failure to list the store directory SHALL be an error, not an empty list.

#### Scenario: Tampered snapshot detected
- **WHEN** a snapshot file's payload no longer matches its `id`
- **THEN** the file is renamed to a `.bad-` name, the snapshot appears as corrupt in `list`, and restore from it is refused

#### Scenario: Unreadable snapshot left in place
- **WHEN** a valid snapshot file cannot be opened by the daemon (permission denied, a directory in its place, a symlink loop) or fails mid-read
- **THEN** it is listed as unsupported, restoring it fails with Io naming the file and the system error, and no `.bad-*` file is created

#### Scenario: Oversized existing snapshot
- **WHEN** an existing snapshot file is larger than 1 MiB
- **THEN** it is listed as unsupported, `read` fails with Io naming the size and the limit, and the file is untouched

#### Scenario: Quarantine that cannot rename
- **WHEN** a snapshot fails validation but the rename to `.bad-*` fails
- **THEN** the operation fails with Io saying the quarantine failed, and the file is not rewritten

### Requirement: Atomic write discipline
Snapshot files and the `HEAD` pointer file SHALL be written with the tmp+fsync+rename idiom (write to `<file>.tmp`, flush, fsync file, rename, fsync directory), matching the existing `StateStore` discipline. A crash at any point SHALL leave either the old state or the new state, never a torn file.

A write SHALL have one of three outcomes: not written (nothing replaced), written and durable, or written but not confirmed durable (only the final directory fsync failed). A write that is not confirmed durable MUST NOT be reported as success.

#### Scenario: Crash during snapshot write
- **WHEN** the process is killed after the tmp file is written but before rename
- **THEN** the store directory contains no partially-written snapshot visible to `list`, and `HEAD` still points at the previous snapshot

#### Scenario: Write failure leaves the old file
- **WHEN** writing `<file>.tmp` fails (for example, a directory occupies that path)
- **THEN** the write is reported as not written, the target file is unchanged, and no tmp file remains

### Requirement: Linear history via parent chain and HEAD
The store SHALL maintain a `HEAD` file naming the most recent snapshot id. Each new snapshot's `parent` SHALL be the id `HEAD` named at creation time. The chain gives a linear history in v1; the field is the extension point for the post-beta history graph and MUST NOT be repurposed.

A snapshot MUST NOT name itself as its parent. When a snapshot is written again under the id `HEAD` already names (repair of a missing or corrupt file), its parent SHALL be the valid parent id recorded in the previous document when one can be recovered and differs from the id, and null otherwise. `HEAD` SHALL never be quarantined: absent or empty means no history; content that is not a 64-character lowercase hex id means no history and is logged; a `HEAD` that cannot be read is an error, so snapshot creation fails.

#### Scenario: Chain continuity
- **WHEN** three snapshots are created in sequence
- **THEN** `HEAD` names the third, whose `parent` names the second, whose `parent` names the first

#### Scenario: Repair never self-parents
- **WHEN** the file `HEAD` names is deleted and a snapshot of the same payload is created
- **THEN** the rewritten file's `parent` is not its own id

#### Scenario: Garbage HEAD
- **WHEN** `HEAD` contains text that is not a snapshot id
- **THEN** the store treats it as no history, logs it, and does not quarantine it

#### Scenario: Unreadable HEAD
- **WHEN** `HEAD` cannot be read (for example, a directory occupies its path)
- **THEN** snapshot creation fails with Io and nothing is written

### Requirement: Pruning policy
The store SHALL keep at most 20 `auto`-trigger snapshots, deleting the oldest (by chain order) beyond that count. `manual` snapshots SHALL be exempt from pruning and persist until explicitly deleted. Pruning MUST NOT break the parent chain for remaining snapshots: the oldest surviving snapshot MAY have a `parent` id that no longer resolves, and `list` SHALL tolerate that.

Snapshot creation SHALL accept a set of protected ids that pruning MUST NOT delete, and pruning SHALL never delete the id being returned. Pruning SHALL be skipped when `HEAD` cannot be read.

#### Scenario: Auto snapshots pruned at 21
- **WHEN** a 21st auto snapshot is created
- **THEN** the oldest auto snapshot file is removed and 20 auto snapshots remain

#### Scenario: Manual snapshots survive pruning
- **WHEN** pruning runs while manual snapshots older than every auto snapshot exist
- **THEN** no manual snapshot is deleted

#### Scenario: Protected id survives pruning
- **WHEN** 21 auto snapshots exist and the oldest is passed as protected to the next creation
- **THEN** the oldest snapshot file still exists afterward

### Requirement: Hash-dedupe on unchanged state
When a snapshot is requested and the computed payload hash equals the id `HEAD` points at, the store SHALL NOT write a new file and SHALL report the existing id as the result.

Deduplication, and reuse of any existing file with the same id, SHALL first read and verify that file and flush it and its directory to disk. A missing file SHALL be written again; a corrupt file SHALL be quarantined and then written again; an unreadable or oversized file SHALL make the request fail with Io, leaving it untouched. When a `manual` snapshot is requested and the existing file is `auto`, the store SHALL rewrite that file's metadata to `trigger: "manual"` with the user's label, keeping the id, parent, creation time, and payload; an existing `manual` snapshot keeps its first label.

#### Scenario: Two consecutive identical auto snapshots
- **WHEN** two mutating requests arrive with no state change between them
- **THEN** only one snapshot file exists for that state and both operations reference the same id

#### Scenario: Dedupe target missing
- **WHEN** the file `HEAD` names was deleted and the payload is unchanged
- **THEN** the file is written again before the id is returned, and `read(id)` succeeds

#### Scenario: Dedupe target corrupt
- **WHEN** the file `HEAD` names is corrupt and the payload is unchanged
- **THEN** it is quarantined, written again, and `list` shows one healthy row for that id

#### Scenario: Manual snapshot of unchanged state
- **WHEN** the latest auto snapshot matches the current state and a manual snapshot labelled "before kernel upgrade" is created
- **THEN** that snapshot is listed as manual with that label and survives any number of later auto snapshots
