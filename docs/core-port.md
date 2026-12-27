# Source-built x86 core

This port rebuilds the existing Locale Emulator hook engine from commit
`ae7160dc5deb97947396abcd784f9b98b6ee38b3`. It retains its NTDLL/syscall,
kernel32/NLS, user32, GDI, registry, timezone and child-injection implementation.
It does not replace the core with a smaller locale-only launcher.

## Source and toolchain

The official source archive was checked against SHA-256
`80040eab31970ec1381bfa57a2c00b507501487efac0220dbd3cd8fb37007941` before extraction
to `Core/upstream`. The original extraction remains unchanged. The working
source copy and modern projects are under `Core/port`.

The `_Compilers`, `_Libs` and `_WDK` executable/library packages are not used by
the build. In particular, the modified linker and prebuilt `MyLib.lib`,
`undoc_ntdll.lib`, and `undoc_k32.lib` are not executed or linked. The supplied
`ml.cpp` implementation is compiled from source. Small native import libraries
are generated with the installed Microsoft `lib.exe` from the two checked-in
`.def` files. Modern SDK declarations replace conflicting intrinsic and
`RtlRaiseException` declarations; the minimal NLS and mount-manager structures
missing from the public SDK are defined in `Core/port/include`.

The project defaults to v143 and Windows SDK `10.0.26100.0`; the local verified
build uses installed MSVC v145 `14.51.36231` and that SDK. It is x86 only. The
managed SDK is independent of this native build.

```powershell
./Scripts/Build-Core.ps1 -NativePlatformToolset v145
./Core/port/Test-Core.ps1 -NativePlatformToolset v145
```

The script also accepts `-MSBuildPath` and `-NativeWindowsSdkVersion`. Outputs
are `Core/build/Release/{LoaderDll.dll,LocaleEmulator.dll,core.sha256}`. Import
and compile logs, the complete input SHA-256 inventory, `sourceTreeHash` and
output hashes are recorded in `Core/build/build-evidence.json` and adjacent
logs. Compiler, linker **and import-library generation** use `/Brepro`.
Consecutive builds in the same local toolchain/workspace produced identical
DLL hashes. Identical bytes across different compilers, SDKs or filesystem
paths are not claimed.

## Native bootstrap and ABI

The injected image must initialize before kernel32 process attach. Standard
Microsoft `link.exe` refuses to delay-load kernel32; the old modified linker
permitted this. `NativeLoader.cpp` replaces that dependency with source-built
native delay-load handling and late resolution of the few kernel32 calls.
The injected DLL's ordinary import table contains **NTDLL only**. User32, GDI
and dbghelp remain demand-loaded from the Windows system directory. The build
fails if an early kernel32/kernelbase/UCRT/vcruntime import reappears. The
loader DLL runs in the initialized worker and uses the standard static CRT
entry point; no external C++ runtime installation is needed.

Static assertions fix the external ABI: 172-byte timezone, 264-byte LEB header
(timezone at 84; count at 256), 64-byte registry entry, 128-byte redirect pair,
and 20-byte process result. `LeCreateProcess` remains WINAPI with its existing
11 parameters. `LeGetCoreCapabilities` is a new WINAPI `ULONG(void)` export;
bit 0 indicates support for the optional region patch and bit 1 advertises
fail-closed core initialization (current capabilities value: 3). The obsolete empty
`noreturn __std_terminate` linker workaround was removed.

Both loader paths now compute the exact LEB copy end. Upstream added the
record array size twice and copied additional bytes beyond the caller's
buffer. The port copies the full 264-byte header plus the validated record and
data extent, limits it to 1 MiB, and rejects bad counts, offsets and string
lengths before creating a target. Guard-page tests place the exact allocation
end immediately before `PAGE_NOACCESS`; zero/one-record requests succeed and
invalid offset/count requests return `STATUS_INVALID_PARAMETER` without a
target. An oversized core DLL installation path is rejected with
`STATUS_NAME_TOO_LONG` instead of truncating its internal fixed path buffer.

## Region integration and UI language behavior

`LERegion/RegionPatch.cpp` is statically linked into the injected core. LEB
`HookUILanguageApi` bit 0 retains UI-language selection; bit 1 opts into the
region patch, without changing the external structure size. The parent loader
does not install the patch into the worker. The target installs it through the
existing user32 load notification / `DelayInitDllEntry` path, after user32's
original DLL entry and before application TLS and executable entry. User32 is
never forcibly loaded early. The flag and locale state propagate to children.

An installation failure terminates the target before application execution
with `0xE04C0000 | (Win32Error & 0xffff)`. The worker translates that status into
an explicit failure. Suspended launches remain suspended before application
TLS; initialization is deferred until the caller resumes them. The manually
mapped core stays alive for the process lifetime, and the optional region
module pins user32 so unloading/reloading it cannot strand a detour.

Core initialization now preserves NTSTATUS failures from native heap/NLS
setup, loader notifications, NTDLL filter/patch installation and required
hooks for modules the application actually loads. Before application code
can execute, a failed target initializer terminates with
`0xE04D0000 | RtlNtStatusToDosError(status)`; the source-pinned worker reports
an explicit general core error. Region installation retains its separate
`0xE04C` status. No diagnostic message box is invoked inside early native
initialization. The old private LCID-cache heuristic remains a best-effort
compatibility aid because public LCID queries have the NTDLL hook fallback;
the ACP/OEM cache setup and requested public UI hooks are required.

Child creation is held suspended through architecture inspection and x86
injection. A successful native x64 classification preserves the existing
out-of-scope skip; an architecture-query failure cannot be mistaken for it.
Internal handles retain the rights needed for injection and failed-child
termination, while successful caller handles are duplicated with their
original requested access and inherit attributes. On failure, termination
and a bounded wait are checked, process/thread handles are closed and cleared,
and kernel success metadata is revoked before returning the failure status.
This also preserves the meaningful Win32 error instead of reporting error 87
for contradictory create-success metadata.

`Core/port/tests/Test-Initialization.ps1` builds separate compile-time fault
DLLs and exact-hash-pinned workers. Its 13 cases cover heap, NLS, kernel32/UI,
GDI, USER32 and NTDLL failures through ordinary and redirected launches, plus
failed child injection. TLS/main sentinels remain absent on initialization
failure. The child case checks native low-access creation, Win32 error and
handle cleanup, rejected-child PID disappearance, and the explicit x64 skip.
Normal `Build-Core.ps1` forces `CoreTestFaultCode=0` and records
`faultInjectionEnabled=false`; there is no runtime or environment fault switch
in the production DLLs.

UI language is now independent of registry redirection. On the observed host,
the original candidate with flags `1` (UI enabled, registry disabled) returned
the profile language from `GetSystemDefaultUILanguage`, but host values from
`GetUserDefaultUILanguage` and `GetThreadUILanguage`. Its cached user/thread
behavior depended on the redirection combination. The port explicitly hooks
those three public APIs when bit 0 is enabled, so flags `1`, `3` and `7` all
return the profile language. With UI disabled, tested flags `0`, `2` and `6`
retain the host's UI language even when registry `LocaleName` is redirected.
This is an intentional bug fix; universal behavior identical to the original
candidate for all option combinations is not claimed. The candidate baseline
must be tested using its recorded legacy expectations.

The observed original-candidate baseline for a Japanese profile (1041) on this
Korean-UI host (1042) is:

| Flags | User UI | System UI | Thread UI | Registry ACP | Registry LocaleName |
| --- | --- | --- | --- | --- | --- |
| 0 | 1042 | 1042 | 1042 | 949 | ko-KR |
| 1 | 1042 | 1041 | 1042 | 949 | ko-KR |
| 2 | 1042 | 1042 | 1042 | 932 | ko-KR |
| 3 | 1042 | 1041 | 1042 | 932 | ko-KR |
| 6 | 1042 | 1042 | 1042 | 932 | ja-JP |
| 7 | 1041 | 1041 | 1041 | 932 | ja-JP |

The raw reports and binary hashes are recorded in
`Core/build/candidate-ui-baseline.json`. Source-core flags 0/2/6 preserve all
three host UI values; source-core flags 1/3/7 explicitly return the profile
value for all three APIs. Locale, ACP/OEM, timezone, registry data and TLS were
checked separately from these UI expectations.

## Applied protections and remaining constraints

* `/GS`, ASLR and DEP are enabled. The normal loader uses CRT cookie setup;
  the manually mapped core seeds its cookie from native time/performance,
  process/thread and address entropy **before** entering GS-protected code.
* The original `.Asuna` RWX merges are removed. Both DLLs have separate code,
  constant and writable data sections and no writable/executable PE section.
* The shadow image in the target also receives section-derived RX/R/RW/NX
  protections after relocation/copy, followed by instruction-cache flushing.
  This protection is not limited to the on-disk PE flags.
* The inherited hook engine still needs executable trampoline allocations and
  temporary writable/executable protection while changing detours. This port
  does not claim that all process memory is permanently W^X.
* **CFG is explicitly disabled in these two core DLLs.** A separate experiment
  enabled compiler/linker CFG and passed the OS-configured checker into the
  manually mapped image rather than leaving its no-op stub. The native probe
  then reproducibly fast-failed with `0xC0000409`. The rejected binaries and
  reproduction are under `Core/build/experiments/cfg-rejected`. Resolving
  manual-map/trampoline call-target registration is future work; successful
  CFG protection is not claimed. The worker and shell retain their own CFG.

Private Windows APIs, syscall hooks, opcode decoding and NLS implementation
scanning remain platform-sensitive. The port also fixes a missing success
return in the NLS cache update and an incorrect GDI function-pointer check.
These fixes do not remove the need for Windows-version regression tests.

## Evidence and release limits

`Core/port/Test-Core.ps1` runs ordinary, suspended-before-TLS, child, redirected
stdin/stdout/stderr and disconnect behavior, along with UI/redirection flag
combinations. It writes hash-bound `Core/build/runtime-evidence.json`.
`Core/port/tests/Test-Abi.ps1` can independently run the four guard-page cases
against a staged core; it writes `abi-evidence.json` in its output directory.
Region TLS, dynamically loaded user32, DLL TLS, child propagation, explicit
failure and mock-program behavior are covered by the separate LERegion suite.

The native probe also checks actual `CP_ACP`/`CP_OEMCP` conversions in application
TLS and after startup. Independent fixed byte/Unicode pairs cover 932 (`82 a0`
to U+3042), 949 (`b0 a1` to U+AC00), 936 (`d6 d0` to U+4E2D) and 950 (`a4 a4`
to U+4E2D), including size queries, reverse conversion and no default-character
substitution. Memory DC/font fixtures check that DEFAULT/ANSI logical charsets
become the configured charset and explicit SYMBOL_CHARSET remains unchanged.
They restore selections and release GDI resources without creating a window.
`-RequireRealizedCharset` additionally checks the selected physical font on
hosts with the corresponding language fonts. A test-only wrong-table build
keeps GetACP correct while producing UTF-8; the harness explicitly rejects it.
The latest full source build records 24 positive NLS/GDI cases, the
negative-oracle check and 30 managed/CLI regressions under the hash-bound
evidence in `artifacts/validation-3.1.0-720ae50f01774b3683b69ca20fb07cdb`.
That validation directory also contains the 13 initialization-failure cases,
four ABI guard-page cases and 122 region cases for the packaged worker/core.

The build import gate parses the ordinary import section and permits exactly
`ntdll.dll`; delay imports are separate. Gate tests reject additional CRT,
kernel32, arbitrary DLL and renamed-module dependencies, and malformed output.

This is local automated evidence on the current Windows 11 x64 host. Clean
Windows 10 22H2/Windows 11 VM, alternate-administrator UAC, original 2.5.0.0
binary correspondence and production signing are separate release gates.
Source rebuild success does not satisfy those gates. The user authorized mock
programs for application-level region validation; those demonstrate the
requested behavior without claiming compatibility with every individual game.

The upstream core source remains LGPL-3.0 under its original notices. The
ported source and source-built components are shipped with the corresponding
source and existing LGPL/GPL license texts; no proprietary legacy compiler or
prebuilt MyLib archive is needed to rebuild them.
