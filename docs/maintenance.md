# Maintenance policy

GitHub Actions runs the normal development build and regression suite on the default branch on the first day of each month at 00:00 UTC (09:00 Asia/Seoul), as well as pushes, pull requests and manual dispatch. This creates development artifacts and does not publish or install a release. Dependabot proposes monthly GitHub Actions updates; review and merge them through ordinary pull requests.

## Monthly .NET security patch update

Update SDK/runtime pins together in one pull request:

1. Read [Microsoft's .NET 10 release metadata](https://builds.dotnet.microsoft.com/dotnet/release-metadata/10.0/releases.json) and the linked release/security notes. Keep the .NET 10 LTS line unless a separate migration is approved.
2. Set the exact SDK version in `global.json`; update `Scripts/Get-Dotnet.ps1`'s portable archive URL/version and the SHA-512 from the official `dotnet-sdk-win-x64.zip` metadata entry. Never bypass hash verification.
3. Update `Scripts/Build.ps1`'s `RuntimeFrameworkVersion`, runtime-config assertions and build-evidence runtime value together. The managed apps must include the same Microsoft.NETCore.App and Microsoft.WindowsDesktop.App patch. Update README and validation references for the adopted patch.
4. Obtain the official portable SDK, run the full development build and regression tests, and inspect the emitted runtime configs, source ZIP and SHA-256 artifacts. Shared runtime file hash conflicts must fail the build; do not resolve them by arbitrary overwrites.
5. Re-run clean Windows 10 22H2/Windows 11 VM checks for a release. Attach actual evidence, update the version-matched release validation record, and use the protected signing environment only after all release gates pass.

Inno Setup and Windows SDK pins are reviewed separately against official release notes. Update the compiler's pinned download hash and publisher checks when upgrading it, and re-run the installer transaction fault fixtures on that exact version. A hook that compiles is not proof of rollback behavior. Record the MSVC toolset and Windows SDK version used by each build.

## Core and Windows changes

The exact 2.5.0.0 baseline remains unavailable. The fixed 2.5.0.1 candidate is permitted only for explicit development builds. Changing core pins requires source/provenance review, x86/export/ABI checks, native locale/child-process probes, embedded worker hash updates, and the complete Windows VM matrix. Never resign the immutable upstream DLLs or label them as a modernized core.

Windows feature updates trigger the same native emulation, console, shell/DPI, elevation and installer matrix before declaring compatibility. Keep `docs/development-validation.json` for actual host checks and `docs/release-validation.json` for clean VM release gates; passing host tests does not complete the VM record.
