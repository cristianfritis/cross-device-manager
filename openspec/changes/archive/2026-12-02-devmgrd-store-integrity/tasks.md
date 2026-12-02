## 1. Test support and fakes

Implements file plan items 12–14 of `docs/designs/devmgrd-store-integrity.md`. No production change. Ends with the existing suite unchanged and green.

- [x] 1.1 Create header-only `tests/support/without_dac.hpp` with `int runWithoutDac(const std::function<int()>& body)`: fork; in the child, clear `CAP_DAC_OVERRIDE` and `CAP_DAC_READ_SEARCH` from the effective, permitted, and inheritable sets through `syscall(SYS_capget/SYS_capset)` (no libcap); run `body`; `_exit` with its result. The parent `waitpid`s and returns the exit code. The child uses no gtest macros.
- [x] 1.2 Add a self-test: a mode-000 file is unreadable inside `runWithoutDac`, both on the host (non-root) and in the root container.
- [x] 1.3 `tests/fakes/fake_pal.hpp`: add `std::deque<core::Error> setEnabledFailures`; `setEnabled` records the call, then returns and pops the front error when the queue is not empty.
- [x] 1.4 `tests/fakes/fake_criticality_prober.hpp`: add `std::function<void()> onProbe`, called at the start of `probe()` when set.
- [x] 1.5 Green build and full unit suite, results unchanged.

## 2. File-access layer

Implements file plan items 1, 2, and 15. Every later group depends on this one.

- [x] 2.1 Create `tests/unit/test_atomic_file.cpp` and register it in the Linux-only block of `tests/CMakeLists.txt` next to `unit/test_snapshot_store.cpp`, with the `readFileBounded`, `listDirectory`, `atomicWriteFile`, and `quarantineFile` cases from file plan item 15 (absent, bytes, at and over the limit, directory, `ELOOP`, `/proc/self/mem` `EIO`, FIFO without blocking, mode 000 under `runWithoutDac`, `ENOTDIR`, tmp-as-directory, quarantine into a read-only directory).
- [x] 2.2 Add the UTF-8 boundary table (RFC 3629 edges; `\0` is valid) and the seeded property test from file plan item 15: about 10,000 inputs of 0–16 bytes, half uniform random and half built from leads `0xC0`–`0xF4` with continuations `0x80`–`0xBF`. Properties: `isValidUtf8` equals "`nlohmann::json(x).dump()` does not throw"; `escapeForMessage` output is valid UTF-8; escaping is injective. The failure message prints the seed and the input in hex.
- [x] 2.3 Declare in `daemon/include/devmgr/daemon/atomic_file.hpp`: `ReadOutcome`, `readFileBounded`, `DirListing`, `listDirectory`, `[[nodiscard]] WriteOutcome { kind; core::Error error; toResult() }`, `quarantineFile` returning `core::Result<std::string>`, `isValidUtf8`, `escapeForMessage` (escapes invalid bytes and `\` as `\xNN`), and `ioFailureText`. Update the header comments.
- [x] 2.4 Implement them in `daemon/src/atomic_file.cpp` as specified in file plan item 2, including opening the directory before the rename. Only a failed final directory `fsync` yields `WrittenNotDurable`.
- [x] 2.5 Adapt the existing callers of `atomicWriteFile` and `quarantineFile` to compile, without changing their behavior yet (`.toResult()`; ignore the quarantine result as today). Groups 3–5 replace these adapters.
- [x] 2.6 Green build; `test_atomic_file` passes; the existing suite is unchanged.

## 3. Snapshot store

Implements file plan items 3, 4, and 16; findings A, B, C, F, J, M2, M6, M19, M20, B14, B15, B17. Write each test first and record that it fails on the current code.

- [x] 3.1 Add the new `test_snapshot_store.cpp` cases from file plan item 16 (A, A2/B14, B15, version table B, C, F, M19, M2, J protected id, M6, M20) and record which ones fail.
- [x] 3.2 Add `protectedIds` to `ISnapshotStore::put` and `JsonSnapshotStore::put`; rewrite the interface comments for `read`, `list`, and `put` as in file plan item 3.
- [x] 3.3 Route `parseFile` through `readFileBounded(…, validation::kJsonMaxBytes)`; introduce the private `ReadResult` with `Disposition` (`Healthy`, `Absent`, `Quarantined`, `Untouched`) and `recoveredParent`; implement the classification and the no-narrowing version rule in `readLocked`.
- [x] 3.4 `headLocked`: bounded read of `HEAD` (128 bytes); absent or empty → none; non-id text → none with one `spdlog::warn`; failed or too large → `Io`; never quarantine.
- [x] 3.5 `put`: serialize inside `try`; check the size limit before writing; verify-or-write the existing file (`fsync` file and directory on reuse); manual promotion; the parent rule; HEAD; `pruneLocked(protectedIds ∪ {id})`. `WrittenNotDurable` → `Io` "snapshot <short id> written, but its durability is not confirmed (…); mutation refused".
- [x] 3.6 `scanLocked`/`scanOneLocked`: `listDirectory` failure → `list()` returns `Io`; one row per id with the healthy-or-untouched file winning; `Untouched` → `unsupported`.
- [x] 3.7 `pruneLocked(keep)`: skip protected ids; skip pruning entirely when `HEAD` cannot be read.
- [x] 3.8 `remove`: route through the new classification; behavior otherwise unchanged.
- [x] 3.9 All `test_snapshot_store.cpp` tests pass, including the existing ones (`FutureFormatVersionListedUnsupportedAndUntouched`, `TamperedSnapshotQuarantinedAndListedCorrupt`).

## 4. State store and startup

Implements file plan items 5, 6, 11, 17, and 21; findings D, G, K, Q1, Q4.

- [x] 4.1 Invert the four tests in `test_state_store.cpp` (rename as listed in file plan item 17) and add the G, Q4, version, and D cases; record which ones fail.
- [x] 4.2 `StateStore::load()`: bounded read; absent → empty; any other outcome → `Io` naming the file and reason; reject a `version` other than integer 1; remove every `quarantineFile` call.
- [x] 4.3 Private `commit(next)`: serialize inside `try`, check the size limit, `atomicWriteFile`, adopt `next` only when written. Rewrite the five mutators to copy, edit, and `commit`, returning `WriteOutcome`; an unknown key in `setGuardSuspended`/`setLastSysfsPath` is `NotWritten` with `NotFound`.
- [x] 4.4 Update the `state_store.hpp` class and method comments (no more move-aside; three-valued writes).
- [x] 4.5 `daemon/src/main.cpp`: construct `StateStore` and `load()` before creating the bus connection; on error log `critical` with path and reason and `return 1`.
- [x] 4.6 Add the IPC test from file plan item 21 (invalid `state.json` → non-zero exit, name never owned, file byte-identical, no `.bad-*`); confirm it fails before 4.5 and passes after.
- [x] 4.7 `test_state_store.cpp` and `devmgr_ipc` pass.

## 5. Snapshot service, request processor, enforcement

Implements file plan items 7–10 and 18–20; findings B1, B10, B11, H, I, J, K, M3, M4, Q2, Q5.

- [x] 5.1 Add the `test_snapshot_service.cpp` cases (H content and name, I mode-000 and symlink loop, M3, J restore of the oldest, K) and record which ones fail.
- [x] 5.2 Add the `test_request_processor.cpp` cases (B1, B1 double failure, B11, Q2, Q5, capture refusal) and rename `EnableDeletesEntryThenRebindsWithStoredHint` → `EnableRebindsWithStoredHintThenDeletesEntry`; record which fail.
- [x] 5.3 Add the `test_enforcement_service.cpp` cases (B10 via `onProbe` removing the entry; M4 via `onProbe` throwing) and record which fail.
- [x] 5.4 `SnapshotService::capturePayload` returns `Result<SnapshotPayload>` with the rules in file plan item 8; `create`, `diff`, and `restore` propagate it; fix the `restore()` header comment.
- [x] 5.5 `SnapshotService::restore`: pass `{id}` as protected; `replaceAll` `NotWritten` aborts with memory unchanged; `WrittenNotDurable` finishes convergence, logs, and returns `Io` naming the safety snapshot. Adapt `reApplyOne` to `WriteOutcome`.
- [x] 5.6 `RequestProcessor::applyDisable`: serialize the entry before the controller call (Q5 refusal); on `NotWritten` re-enable with the returned driver and return the B1 text, or the double-failure text; on `WrittenNotDurable` return the "applied, durability not confirmed" text with no rollback.
- [x] 5.7 `RequestProcessor::applyEnable`: hardware first, entry kept on failure; on removal `NotWritten` return and log the Q2 text; on `WrittenNotDurable` return the "applied, durability not confirmed" text. Replace the comment at lines 97-98 with the new order and reason.
- [x] 5.8 `EnforcementService::maybeReapply`: lock → probe → re-read by key (stop if gone) → recompute `needsApply` → guard → act → store writes, all under the lock. Wrap `sweep()` and `onHotplug()` in `catch (const std::exception&)` and `catch (...)` with `spdlog::error`.
- [x] 5.9 Every error text added in this group names the operation and the file or device via `ioFailureText`/`escapeForMessage`.
- [x] 5.10 Add the parameterized `cli/tests/test_cli.cpp` case from file plan item 22 (each new daemon text as `Io` → exit 5).
- [x] 5.11 All unit, CLI, and IPC tests pass.

## 6. Documents

Implements file plan items 24 and 25.

- [x] 6.1 `docs/COMPATIBILITY-POLICY.md` §2: version comparison without narrowing; the wider meaning of `unsupported`; a downgrade note that 0.6 quarantines files this version leaves in place.
- [x] 6.2 Add the Q3 restore-limit entry to `README.md` "Restore limits", `BETA-TESTING.md` "Before you start", and `docs/RELEASE-NOTES-TEMPLATE.md` "Known limitations".
- [x] 6.3 Add the `README.md` troubleshooting entry "devmgrd will not start: cannot load state.json" (`journalctl -u devmgrd` or the OpenRC log; fix permissions; moving an invalid file aside discards every recorded disable).
- [x] 6.4 Add the upgrade behavior changes to `docs/RELEASE-NOTES-TEMPLATE.md`.

## 7. Gates

- [x] 7.1 Host: `cmake --build build -j24`, `cmake --build build/nosdbus -j24`, `ctest --test-dir build --output-on-failure` (non-root).
- [x] 7.2 Container as root: `docker compose -f test/docker-compose.yml build unit && docker compose -f test/docker-compose.yml run --rm unit`. Confirm the `runWithoutDac` tests ran rather than skipped.
- [x] 7.3 `scripts/check-format.sh --container` (clang-format 18) and the CI clang-tidy command inside the unit container.
- [x] 7.4 Owner manual checks on the OpenRC host: CUJ 1 (snapshot owned by another user → `unsupported`, file not renamed), CUJ 4 (Latin-1 `devmgr-*.conf` → verb refused naming the file, daemon alive), and Q1 (`chmod 000 /var/lib/devmgrd/state.json` → `rc-service devmgrd start` fails naming the path; restore the mode → starts).
- [x] 7.5 `openspec validate devmgrd-store-integrity --strict` passes.
