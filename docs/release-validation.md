# Release validation

This document is an acceptance checklist, not evidence that the checks passed. Record the OS build, package SHA-256, architecture, installation mode, tester, UTC time and output or screenshot for every completed scenario. Set `release-validation.json.complete` only after all required scenarios have evidence for the matching version. A development installer is not a validated release.

## Core baseline and provenance

The required source baseline is [ae7160dc5deb97947396abcd784f9b98b6ee38b3](https://github.com/xupefei/Locale-Emulator-Core/tree/ae7160dc5deb97947396abcd784f9b98b6ee38b3). The [official v2.5.0.0 release](https://github.com/xupefei/Locale-Emulator/releases/tag/v2.5.0.0) exists but its GitHub API returned `assets: []` on 2026-10-14. Therefore its original DLLs have not been recovered or verified.

An explicit `-AllowCandidateCore` development build uses the [official v2.5.0.1 asset](https://github.com/xupefei/Locale-Emulator/releases/tag/v2.5.0.1). Its release notes describe a LEGUI launch fix; that statement does not prove binary correspondence to the pinned source. `Core/manifest.json` records exact archive and DLL hashes, x86 architecture, exports and the absence of Authenticode signatures. `Core/source-evidence` preserves relevant upstream headers, projects and licenses. Only the two named DLLs are extracted by the acquisition script; upstream EXEs are never run.

Both candidate DLLs have writable executable `.Asuna` sections and no GS/CFG instrumentation. These match directives in the pinned source and remain legacy risks to investigate in the next core port. Observed normal and delay imports are Windows loader, NLS, GDI, USER32 and debugging functions; a static import list alone cannot certify safety. The worker verifies both hashes before loading the core from its own directory.

## Automated checks

- Run `dotnet run --project Tests/LocaleEmulator.Tests.csproj -c Release` and preserve its output.
- Build the selected core explicitly: `Scripts/Build.ps1 -SourceBuiltCore` invokes only the standard MSVC/Windows SDK source projects; `-AllowCandidateCore` is an independent development comparison mode. Combining the switches or a failed source build must not select candidate DLLs.
- Compile the x86 worker with ABI size/offset assertions and the exact selected core's hashes embedded at compile time, and the x64 shell with the configured native security options.
- Inspect both core DLLs without loading them: PE32 x86 DLL headers, required named exports, SHA-256, Authenticode state, ASLR/DEP/CFG flags and writable executable sections. Source builds must export `LeGetCoreCapabilities` from the loader. Save `Core/build/build-evidence.json`, staged `x86/core-inspection.json` and the selected hash list.
- Compile and run `LERegion/tests/RegionTests.vcxproj` with its controlled x86 `RegionProbe` fixture. Exercise exact positive patterns and negative/short/unsupported patterns, page protections and lifecycle behavior; preserve the output alongside the real worker/core integration output.
- Run native worker and shell smoke tests in an isolated process. Do not load an unreviewed DLL into Explorer.
- Preserve `nls-verification.json`: actual ACP/OEMCP encoding and decoding, logical GDI charset, UI, child-process and suspended-TLS checks for all four supported locale fixtures. A separate test-only probe with an intentionally wrong ACP conversion must fail the assertions while its `GetACP` value remains correct.
- Fault-inject core initialization and required NLS/UI/GDI hook failures in separate test builds. Require an explicit worker failure and nonzero exit before the target's TLS or application work executes; a diagnostic log alone does not satisfy this check. Keep the fault builds out of the installation payload.
- Publish all three managed apps self-contained for win-x64. Duplicate runtime files must have identical SHA-256 values when their outputs are merged.
- Use the SHA-512-verified portable SDK 10.0.402 and verify that all three runtime configs include Microsoft.NETCore.App and Microsoft.WindowsDesktop.App 10.0.13. Build-scoped SDK/NuGet caches stay under `.tools`; global environment and SDK installation are unchanged.
- Compile the installer and verify every staged payload hash. Confirm development output has `-dev-unsigned` in its filename.
- Confirm `Build.ps1 -Production` fails before packaging when the exact baseline, version-matched VM matrix, or signing credentials are absent.
- Preserve `artifacts/installer/build-evidence.json`, the source ZIPs, installer and SHA-256 files from a successful build. The source ZIP is the actual worktree, not the old Git HEAD; the pinned upstream source archive is retained without running its historical compiler/WDK/library archives.

## Clean Windows VM matrix

Run each scenario on Windows 10 22H2 x64 (build 19045) and Windows 11 x64, with no .NET desktop runtime installed. Also confirm installation is refused on ARM64, x86 Windows and older Windows 10 builds.

| Area | Required scenarios and result |
| --- | --- |
| Installation | Default current-user installation without UAC; all-users installation with UAC; explicit 64-bit HKCU/HKLM COM registration; no managed COM module loaded into Explorer; offline installation from one EXE. |
| Upgrade | Upgrade from the legacy app and a previous modern version; hold the old native DLL open; verify new version registration switches only after file hashes pass; fault-inject registry access denial and confirm old registration is restored; reboot removes only the superseded owned DLL. |
| Removal | Current-user and all-users removal; loaded DLL deferred deletion; keep `%LocalAppData%\Locale Emulator\LEConfig.xml` and per-program `.le.config`; do not remove a registration redirected to another installation. |
| Settings | First normal user launch imports legacy installation XML once; URI-encoded/non-ASCII legacy paths; preserve GUIDs and existing destination; malformed XML, mixed valid/invalid profiles, access denial, locked files, disk/write failure preserve original files and report errors. |
| CLI | Direct path, `-run`, `-runas`, `-manage`, `-global`; spaces, empty strings, quotes, backslashes, trailing backslash and Korean paths; preserve profile parameter precedence; preserve working directory and meaningful failure exit codes. |
| Execution | Console stdin/stdout/stderr; GUI app; child process; normal and explicit admin profile; UAC cancellation and different-admin-account approval; 30-second worker startup timeout; peer PID mismatch; oversized, malformed and truncated pipe messages; core missing/hash mismatch. |
| Suspension | Suspended target stays suspended, initial start result arrives, application resumes only when a debugger/test explicitly requests it, and launcher waits for actual termination. |
| Emulation | Compare Japanese, Korean and Chinese ACP/OEMCP, LCID, UI language, charset, timezone and registry redirection to baseline using an x86 probe. Preserve actual observed output and ABI metadata. |
| Region patch | Disabled by default and missing XML fields; opt-in round-trip through global/app editors, worker framing and native profile saving; unsupported legacy core explicitly rejects the option. Validate both supported instruction patterns, bounded scanning and negative patterns, selected locale preservation, TLS callbacks, strict suspended start, child processes, ordinary/admin profiles and the user-approved mock applications. The mock must perform real work when enabled and block it when disabled. An external game is not required by the accepted scope, and compatibility with an untested game is not claimed. |
| Explorer | Executable and supported associated-file menus for local files, including local extended-length paths; default association verbs and managed PE architecture eligibility match the launcher; UNC, mapped network and device namespace paths are excluded before file access; profiles and local profile options; language strings; shortcuts and icons; 100%, 150%, 200% DPI; rapid repeated context menus without cumulative GDI/COM handle growth; malformed settings never crash Explorer. Windows 11 uses “Show more options”. |
| Updates | Weekly UTC interval over month/year boundaries; offline, cancellation, timeout, rate-limit/non-success, bad JSON and unexpected version/tag; links always target the fixed maintenance repository over HTTPS; no automatic install. |
| Security | Ordinary launch never retries as admin; no blanket `Zone.Identifier` deletion; no executable XAML loading; DLLs use verified absolute paths; production owned modules and installer have valid SHA-256 Authenticode signatures; upstream core signature state is disclosed separately. |

## Packaging and rollback boundaries

The installer defaults to current-user mode, exposes the vendor-supported all-users selection, and writes registry values in the chosen 64-bit hive. Shell DLLs live under `shell/<version>`; the launcher is at the app root; x86 worker and core are in `x86`. Settings migration occurs on first normal user launch rather than during elevated setup. Installation scope is independent: an existing HKCU handler can shadow a newly installed HKLM handler and must be managed in its own scope.

Before registration is changed, every installed payload file is checked against a SHA-256 inventory whose own hash is embedded at compile time. `CreateUninstallRegKey=FinalizeInstallation` evaluates verification and registration immediately before uninstall registration, inside Inno Setup's fatal installation transaction. Actual fault fixtures proved that both `AfterInstall` and `ssPostInstall` swallow exceptions, so neither is used for critical failure checks. The chosen Boolean directive fault fixture returned exit 4, logged fatal rollback, and removed the failed payload; its control returned exit 0 and preserved the copied bytes without writing an Add/Remove Programs key. Prior registration values, their REG_SZ/REG_EXPAND_SZ types and whether each key existed are saved and restored if any write fails; existing empty keys are preserved, and restoration failures are reported explicitly. `Installer/RegistryTransaction.iss` is shared by the real setup and an eight-case isolated HKCU fixture covering rollback, empty-key preservation, type preservation, unrelated values/subkeys, partial removal, actual failed writes, unsupported value types and cleanup. Only a previously registered DLL in this installation's canonical `shell/<numeric version>` layout, with no reparse points in the application/shell/version/file paths, is scheduled for reboot deletion. Uninstall verifies ownership and removes only matching owned values, followed by empty-key cleanup, in the fatal `usUninstall` phase before files are removed; it aborts on registry failure and restores partial changes. User profiles are preserved. Test interrupted setup and removal in VM snapshots before release; registry rollback cannot recover external manual edits made during setup.

## Core source port and remaining acceptance

The 3.1.0 source port uses the fixed source and standard toolchain. Its build evidence must distinguish compilation, actual runtime behavior, complete security hardening and correspondence to the original binary; none implies the others. Complete the following before a production core switch:

1. Reproduce the existing ABI and baseline probe output using documented original inputs; inspect the custom linker, prebuilt libraries and WDK dependencies without executing unreviewed archived tools.
2. Replace custom compiler/linker and prebuilt library dependencies with standard supported MSVC/Windows SDK source builds. Retain necessary exports/calling conventions and record reproducible build hashes.
3. Remove writable executable section merging where feasible; apply `/GS`, `/sdl`, ASLR, DEP and CFG individually, checking injector/loader and child process behavior at each change.
4. Run the complete emulation and VM matrix with old/new cores. Investigate NTDLL/private API behavior across Windows builds and require documented evidence before changing the production core manifest.
5. Publish corresponding source and license notices with release binaries. Monthly .NET/dependency patches and Windows feature updates rerun this matrix; no telemetry or background auto-install is introduced.

## Current validation environment

[release-environment.json](release-environment.json) records the read-only host inspection. Hyper-V services are running, but the current medium-integrity process is not authorized to enumerate or use VMs; Windows Sandbox is unavailable. No code-signing certificates were found in the current-user or local-machine personal stores. Consequently host unit/integration fixtures cannot be recorded as clean Windows 10/11 VM or production signing passes. Installation and Explorer registration on the main host are outside the automated host checks.
