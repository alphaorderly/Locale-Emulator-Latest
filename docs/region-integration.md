# Optional region patch integration

This integration implements the region-only behavior inspected in the user's
`E:\Utility\RegionLoader\RegionLoaderSingle` source. It does not install the
source loader's hardcoded Japanese locale IAT thunks: Locale Emulator remains
responsible for the selected profile's code pages, LCID, UI language, time zone,
and child-process emulation. The profile option is opt-in and defaults off.

## Provenance

The external directory was inspected read-only. No original executable was run,
and no file in that directory was changed. The following SHA-256 values identify
the inspected source, rather than claiming correspondence with its binaries:

| Source | SHA-256 |
| --- | --- |
| `src/single_hooks.cpp` | `ba162b46aefc661069c553ec11e5b985d03b491842f9a3c726678ec872ed33e1` |
| `src/remote_hook.asm` | `28bc070af8bcb1e663a32e9c19cf8dc86b0a9e8c21683152888feb4f8f7b49d9` |
| `src/launcher.cpp` | `0179f7ef97c4908156b9a22dc0f2318148d2a2fb0fa813a45df0b37ecf201803` |
| `tests/combined_target.cpp` | `4bc0a5f76efea95c1bebd1c88ff937761e6845ebcd6e5451809fd9756876b208` |

No explicit license, copyright holder, or author attribution was present in the
inspected project files or README. The README describes its locale hooks as an
independent implementation that refers to Locale Remulator's API coverage.
This repository contains a new C++ implementation of the region behavior and
new tests; it does not copy the external assembly blob, Japanese IAT hook source,
or external binaries. The external source is not bundled in release archives.
This record does not grant additional rights to redistribute that source.

## Loading and ABI contract

`LERegion/RegionPatch.cpp` is statically linked into the rebuilt x86 core. Its
POD C ABI is declared in `RegionPatch.h`:

```cpp
BOOL __stdcall LeRegionInstall(HMODULE initializedUser32, LE_REGION_ERROR* error);
BOOL __stdcall LeRegionUninstall(LE_REGION_ERROR* error);
```

The caller passes the existing initialized `user32.dll` module. Installation
does not load DLLs, start remote threads, resume suspended processes, wait for
loader locks, initialize the C++ runtime, or perform file/network access. Error
code and bounded error text are returned explicitly. A repeated successful
install is idempotent. Explicit uninstall requires all other threads to be
quiescent; it is not a concurrent hot-unload API.

The rebuilt core's injected shadow image has process lifetime and is not a
normal FreeLibrary-removable Ldr module. The parent worker likewise retains
its loaded core until the target exits. Successful region installation pins
the existing user32 mapping with `GetModuleHandleExW(PIN | FROM_ADDRESS)` so a
game's dynamic FreeLibrary/LoadLibrary cycle cannot invalidate trampoline
addresses or silently skip a replacement mapping. Explicit uninstall does not
undo this Windows lifetime pin.

The core integration point is the existing delayed user32 module hook:
after user32's own DLL initialization, before the application's TLS callbacks.
If user32 is loaded later, the same core notification path handles that load.
The existing `LEB.HookUILanguageApi` field retains its size: bit 0 selects the
old UI-language behavior and bit 1 selects region patching. The child-process
LEB copy preserves both bits. No advance-to-entrypoint debugger helper is
used: enabling region patching must not execute TLS or entrypoint while a
`RunWithSuspend` process remains suspended.

The rebuilt core invokes the module from its existing user32 initialization
path and propagates both option bits into child processes. Unlike the original
core's ignored module-hook return values, a refused region installation stops
the target with reserved status `0xE04C0000 | Win32Error`. The worker decodes that
status only for a region-enabled request and returns an explicit Failed frame.
The current source core also advertises capability bit 1 for fail-closed core
initialization. Required NLS/module-hook initialization failures use reserved
status `0xE04D0000 | Win32Error`, which a source-pinned worker reports as Failed.
The ordinary application exit-code contract remains unchanged otherwise.

## Matching and failure behavior

Both `MessageBoxA` and `MessageBoxW` must have the supported x86 five-byte entry
`8B FF 55 8B EC`. Unknown entries, including third-party detours, are rejected
without overwriting them. Both trampolines are prepared read/write, finalized
execute/read, and instruction-cache flushed before modifying either API.
Failure installing the second API rolls the first API back. If rollback itself
fails, executable trampoline storage remains alive and the caller receives an
explicit fatal startup error. Every entry rollback flushes the restored bytes
before releasing executable storage. A failed rollback confirmation retains
that storage and refuses further installation until a successful explicit
cleanup; error codes from the original failed operation are preserved.

A matching message starts with the exact ANSI or UTF-16 prefix `This`. The
caller's executable code is scanned at the original 128 candidate start
positions for:

* `32 C0 E9` followed by its complete displacement: replace `32 C0` with NOPs;
* `6A 00 6A 00 6A 02` with an indirect `FF 15` call at offset 7, 8, or 11:
  change the last pushed argument from 2 to 0.

Only a successfully committed matching patch suppresses that message and
returns zero, matching the original region loader. Ordinary messages, unknown
patterns, unsupported memory, and failed runtime patches forward to the real
MessageBox implementation.

VirtualQuery, access-violation/in-page-error guards, executable-memory checks,
and complete-instruction bounds restrict access to committed readable memory.
The scan never crosses a region with different protection and leaves guard
pages untouched. Only changed bytes are written; the scanned snapshot is
rechecked first. Process-local serialization prevents two region callbacks
from editing the scan concurrently. Writes temporarily enable execution/read/
write on the affected code range, flush the instruction cache, and restore the
old protection. Flush/protection failures attempt byte and protection rollback
and preserve the ordinary message behavior. An unrelated thread that unmaps or
rewrites the caller concurrently is outside the supported patch contract.

## Native tests and remaining integration gates

Build `LERegion/tests/RegionTests.vcxproj` and `RegionProbe.vcxproj` as Release
Win32 with the repository's MSVC/Windows SDK selection, then run:

```text
LERegion.Tests.exe <absolute path to LERegion.Probe.exe>
```

The tests use allocated synthetic code and isolated helper processes. They
cover both patterns and all second-pattern offsets, first/last/ineligible scan
positions, incomplete instructions, no-access and guard pages, ANSI/Unicode
text boundaries, restored page protections, injected flush/protection/install
failures, transactional two-hook rollback, unsupported prologue rejection,
idempotence, uninstall, and unchanged host ACP/LCID. The helper exercises real
ANSI/Unicode hooked calls from a TLS callback and main, and ordinary/no-match
MessageBox forwarding; it closes only its own test dialogs automatically.

Local standalone validation on 2026-10-15 passed under x86 MSVC v145, Windows
SDK 10.0.26100.0, `/W4 /WX`, ASLR, DEP, and CFG. The test observed unchanged
ACP 949 and LCID 1042. This does not establish core initialization order.

The helper also offers `--expect-region`, `--expect-region --spawn-child`, and
`--expect-no-region` modes for worker/core integration tests. In these modes it
does not install its own hook: the actual injected core must satisfy the TLS
and child assertions. The `--self-install --ordinary` mode is standalone only.
`--marker "absolute-file-path"` makes the helper create `absolute-file-path.tls`
at the very start of its application TLS callback, using Win32 CreateNew and
WriteFile only. Main later creates the report itself, preserving the PID,
profile ACP/OEMCP/LCID, TLS outcome, signature count, and I/O/child outcomes. The
worker suspend tests assert that both files remain absent until the test
explicitly resumes the primary thread exactly once, then require both reports.

`--mock-allow` and `--mock-block` exercise actual application behavior. A mock
regional restriction performs both original code-pattern decisions in TLS and
main. With the option off, the restriction blocks the application with exit 77
and no work result. With it on, the decisions permit execution and the mock
computes and writes the sum of 1 through 100 (5050). The Japanese and Korean
profiles retain their own ACP and LCID. A same-thread CBT hook closes only the
mock's message boxes, including in TLS, without waiting on another thread that
could be blocked by the loader lock.

`RegionDynamicProbe.vcxproj` builds `LERegion.DynamicProbe.exe` without user32
imports. Its TLS callback verifies that user32 is absent; main then loads it
through the Windows loader and calls the same APIs. `--load-payload` instead
loads `LERegion.Payload.dll`, whose user32 dependency and TLS callbacks exercise
the game-DLL loading case. The DLL creates separate `.dll.tls` and `.dll`
reports; both the DLL and EXE run the regional restriction and work-result
checks. These helper DLLs and executables are test artifacts, not installed
runtime dependencies.

`Test-RegionWorker.ps1` uses actual version-1 worker frames (ordinary kind 1 and
redirected-I/O kind 6), authenticates the pipe client PID, validates the real
target PID and Started/Completed results. The static fixture runs 32 cases;
dynamic and DLL fixtures add four user32 free/reload cases each, for 36 each:

```powershell
./LERegion/tests/Test-RegionWorker.ps1 -WorkerPath <worker> -ProbePath <static-probe> -RunMatrix
./LERegion/tests/Test-RegionWorker.ps1 -WorkerPath <worker> -ProbePath <dynamic-probe> -Fixture dynamic -RunMatrix
./LERegion/tests/Test-RegionWorker.ps1 -WorkerPath <worker> -ProbePath <dynamic-probe> -Fixture dll -RunMatrix
```

Each matrix covers Japanese/Korean, ordinary/redirected I/O, normal execution,
pre-TLS suspend/resume, child inheritance, option off, the region bit independent
of the UI-language bit, mock allowed/blocked behavior, and the suspended mock.
The deferred-load variants also assert that FreeLibrary/LoadLibrary preserves
the pinned user32 mapping and the subsequent real API calls remain patched.
Each passing case records native
binary SHA-256 values in `verification.json` and rejects files changed during
the case; the aggregate `matrix-verification.json` also rejects different
builds across its cases. Passing results from another build are not substituted.

Twelve cases directly combine the region option with
Simplified and Traditional Chinese profiles: static/TLS, dynamic-user32, and
mock-DLL fixtures, each with ordinary and redirected I/O. All keep their NLS
values and time zone and complete the mock's work result. The selected Windows
values are:

| Profile | ACP/OEMCP | LCID | Charset | Windows time zone | Bias |
| --- | --- | --- | --- | --- | --- |
| `ja-JP` | 932 | 1041 | 128 | Tokyo Standard Time | -540 |
| `ko-KR` | 949 | 1042 | 129 | Korea Standard Time | -540 |
| `zh-CN` | 936 | 2052 | 134 | China Standard Time | -480 |
| `zh-TW` | 950 | 1028 | 136 | Taipei Standard Time | -480 |

The helper reports and checks actual ACP/OEMCP, user/system
LCID, `GetTimeZoneInformation` bias and return status, and mock work results.
Request charset and Windows time-zone identifiers are recorded in each proof.

### Current final package validation

The full source-package build completed successfully on 2026-10-15 with
**122/122** actual-worker mock scenarios against the same staged runtime:
104 static/dynamic/DLL matrix cases, four unsupported-entry initialization
failures, two Korean/space-path reload/suspend cases, and twelve Chinese-profile
mock cases. All reports and proofs for this run are under
`artifacts/validation-3.1.0-720ae50f01774b3683b69ca20fb07cdb`; its staged payload is
`artifacts/payload-3.1.0-f3c06d9983954b65ba502fd1acacc2b7`.
`artifacts/installer/build-evidence.json` lists every matrix and individual
case proof, while the staged `x86/core-selection.json` records the 122-case
count and disabled production fault injection. The package evidence is indexed
in `docs/development-validation.json`.

The same build passed 30 managed regression scenarios, seven native shell
test groups, 24 NLS/GDI cases and their deliberately incorrect ACP negative
oracle, 13 isolated core-initialization/child-injection failure cases, and four
ABI guard cases. The NLS and initialization proofs are respectively
`nls-verification.json` and `core-initialization/initialization-evidence.json`
under the validation directory; ABI evidence is under `core-abi`.

The current tested staged native binary SHA-256 values are:

| Native binary | SHA-256 |
| --- | --- |
| `LEWorker.exe` | `f1bbf3b2eae106e9089851de9090425b9f6503bb822b65011944652a97f2bc13` |
| `LoaderDll.dll` | `58d9e817bf0e2d536e5fd12e8527bc19b080266ec61670381c93e7ceda892c0a` |
| `LocaleEmulator.dll` | `94ea417bf97e0e262174afa2f5bd9771f5893f8d7c81b1475e7a8c7b96159eb4` |

These core builds passed with GS, ASLR, DEP, separate PE/shadow code and data
protections, and pinned user32 lifetime. Core CFG remains explicitly disabled
after an enabled build failed actual-process testing; the standalone helper
projects pass with CFG. Later core or worker builds must repeat the runtime
tests and retain their own staged binaries and validation directory.

### Historical validation batches

Before the current fail-closed core update, an earlier reproducible package
passed 110 worker scenarios and a separate twelve-case Chinese-profile batch.
That earlier payload was
`artifacts/payload-3.1.0-82c2032c8185454696c72fce1215d15e`, with worker
`9097256750c836941223e217a1cb2a7769b6138b2cd08341628d46a0bd43fda9`, loader
`3820e1b8c027b27d91c7177cea0a67f7eddab5c7b3356843a946f79b5e2f0099`, and emulator
`6ee18c49d35e5cad7d9dfe02a7d83e5df30286944fb67f29a0f140c8ab7b59fe`.
Its 110-case evidence remains under
`artifacts/validation-3.1.0-84675607314b430a99dd0419f489784a`; the separate
Chinese batch remains at
`artifacts/validation-region-chinese-a932c0eb57874041914f21d04446d891/summary.json`,
with its fixtures under `artifacts/native/region-chinese-tests`. These are
historical results, not substitutes for the current package's 122-case run.

### Unsupported entries and release gates

The deferred-load helper's `--unsupported-entry` mode registers a test-only
NTDLL load notification and changes the target's private MessageBoxA mapping
to an unsupported entry before the core installs its hook. No system DLL file
is changed. `Test-RegionWorker.ps1 -Fixture dynamic -UnsupportedEntry` verifies
that the core refuses installation, the worker returns Failed/ERROR_NOT_SUPPORTED,
the worker process exits nonzero, and no application work report is produced.
The same check also runs with `-Fixture dll` and `-Redirected`.

The user selected mock applications for functional validation; an external
game is not required for this task's tests. Compatibility with an untested
game is not claimed. Clean supported Windows 10/11 VM checks, cross-account
administrator execution, and release signing remain separate release gates.
