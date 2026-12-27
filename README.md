# Locale Emulator

Locale Emulator runs supported 32-bit Windows programs using a selected language, code page and time zone. This maintenance branch moves the WPF apps to .NET 10, runs the x86 core through a separate native worker, and replaces the managed Explorer extension with a native x64 COM module. The 3.1.0 work adds a source-built core and an optional per-profile region patch.

Supported systems: **Windows 10 22H2 (build 19045) and Windows 11 on x64**. Windows 11 displays the menu through **Show more options**. ARM64, x86 Windows and emulation of 64-bit target applications are outside this release.

Explorer menus support local-drive paths, including local extended-length paths. Explicit UNC paths, mapped network drives and device namespace paths are excluded before file access. The CLI retains its existing path handling for supported 32-bit programs.

## Current release status

This branch is under development. Packaging produces one self-contained installation EXE, but development packages are explicitly named `*-dev-unsigned.exe` and are not validated production releases.

The required original 2.5.0.0 core asset is currently absent from the [official release](https://github.com/xupefei/Locale-Emulator/releases/tag/v2.5.0.0). `-SourceBuiltCore` selects the standard-toolchain source port; `-AllowCandidateCore` selects the [official 2.5.0.1 asset](https://github.com/xupefei/Locale-Emulator/releases/tag/v2.5.0.1) for development comparison. These choices are mutually exclusive, and a source build failure never silently falls back to downloaded DLLs. The candidate's provenance, SHA-256, x86 PE architecture, exports and unsigned status are recorded in [Core/manifest.json](Core/manifest.json). Correspondence to the original 2.5.0.0 binaries and the full clean Windows VM validation remain release requirements.

The source-port build and runtime compatibility validation are separate. The port enables stack protection, ASLR and DEP and removes writable executable PE sections. CFG remains disabled after a fail-fast compatibility test; private Windows API hooks and temporary executable-memory changes still need continuing regression coverage. The build evidence records these limits. See [release validation](docs/release-validation.md) and the [core port notes](docs/native-core.md).

## Build

Install the .NET SDK pinned by `global.json`, Visual Studio with C++ x86/x64 build tools, and Windows SDK 10.0.26100.0. The build script uses the installed MSVC toolset and records it with the fixed Windows SDK version. Run commands in PowerShell 7 from the repository root:

```powershell
# Functional managed regression checks
dotnet run --project Tests/LocaleEmulator.Tests.csproj -c Release

# Rebuild the core, test region integration, publish, and package
./Scripts/Build.ps1 -SourceBuiltCore

# Compare ordinary execution with the pinned official development candidate
./Scripts/Build.ps1 -AllowCandidateCore
```

The source build uses `Scripts/Build-Core.ps1` and `Core/port` with standard MSVC and Windows SDK tools. Candidate acquisition verifies the pinned archive and extracts only the two core DLLs. Packaging inspects PE32 x86 headers and required exports, records security flags and hashes, and compiles the selected DLL hashes into the worker. It obtains a SHA-512-verified portable Microsoft SDK 10.0.402 and a pinned, Authenticode-verified Inno Setup 6.7.3 compiler in the repository's `.tools` directory. The payload includes .NET 10.0.13. The build does not register the application's Explorer extension or install the application on the development machine.

Outputs are placed in `artifacts/installer` with SHA-256 files and source archives; the complete payload is under `artifacts/payload-<version>-<id>`. Native fixtures use a matching `artifacts/native-<version>-<id>` directory so later builds preserve the binaries referenced by earlier proofs. The modern source archive includes the actual working tree, `Core/port`, and `LERegion`; the separately hashed upstream archive preserves the fixed core source and unexecuted historical build inputs. Shared files from the three self-contained app publishes must have identical hashes before they can be merged. Use `-SkipInstaller` when only a staged payload is needed. `-Version` defaults to `3.1.0`; the source-built core currently supports `Release` only.

A production source build uses `./Scripts/Build.ps1 -SourceBuiltCore -Production`. It requires a verified exact baseline, a completed version-matched [VM validation record](docs/release-validation.json), tests, and an available signing certificate identified by `LE_SIGN_CERT_SHA1`. Owned EXEs and managed/native DLLs, source-built core DLLs, the installer and its uninstaller use SHA-256 Authenticode and RFC 3161 timestamping; immutable original baseline DLLs keep their recorded signature state. Source-built DLLs are signed before their hashes are compiled into the worker. CI creates development artifacts only by default; signed release builds require a protected self-hosted signing runner and an explicitly enabled release environment. Nothing is published automatically.

## Installation and profiles

1. Run `LocaleEmulator-<version>-win-x64*.exe`. Setup appears in Korean, Japanese or English to match Windows.
2. Choose installation for the current user (no administrator approval needed) or for all users, then finish the wizard. A desktop icon is optional, and the profile editor can be opened from the last page.
3. Right-click a 32-bit program and choose the Locale Emulator menu. On Windows 11, open **Show more options** first.

Development packages are unsigned, so Windows SmartScreen can show a warning. Compare the file with its `.sha256` file before running it. Remove the application from Windows **Installed apps**.

The single installation EXE includes the .NET desktop runtime. Current-user installation is the default; all-users installation is also offered and requires elevation. The x64 Explorer DLL is installed in a versioned `shell/<version>` directory, and the worker plus selected core are placed together in `x86`.

Global profiles are saved to `%LocalAppData%\Locale Emulator\LEConfig.xml`. On first normal user launch, an available old installation config is imported without overwriting an existing destination or deleting the source. Existing profile GUIDs and XML fields are preserved. Per-program `<program>.le.config` files stay beside their programs. Uninstall preserves these settings.

The historical `LEInstaller` and managed `LEContextMenuHandler` sources are retained for reference and excluded from the active build and package. Use the Inno Setup installer for the maintained version.

Actual host results are recorded separately in [development validation](docs/development-validation.json). The [maintenance policy](docs/maintenance.md) describes monthly CI checks, dependency updates and the linked SDK/runtime/hash pin update process.

## Optional region patch

The region patch is an opt-in profile setting and stays disabled for existing profiles. It targets the specific MessageBox-related x86 instruction patterns identified in the supplied RegionLoader source; it is not a general bypass for every region restriction. It uses the selected Locale Emulator language settings rather than forcing Japanese. A worker rejects the option when the selected core lacks its explicit capability, including the original 2.5.0.1 candidate. Preserve source provenance and confirm the original RegionLoader redistribution terms before publishing a derived release.

## Command-line compatibility

The launcher retains direct path execution and `-run`, `-runas`, `-manage`, `-global`. A configured profile `Parameter` retains precedence over extra CLI arguments. Argument quoting preserves spaces, empty arguments, quotes and trailing backslashes. Ordinary execution errors are reported and do not automatically trigger an administrator retry.

The CLI returns the target application's exit code after a successful launch. Launch or region-hook initialization failures return an error instead of being reported as successful execution.

## Translations

Translate string and font values in `LEGUI/Lang/DefaultLanguage.xaml` and the shell strings in `LEContextMenuHandler/Lang/DefaultLanguage.xml`. The app reads the permitted values as data; downloaded XAML is not instantiated as objects.

## License and acknowledgments

The original project is by [xupefei](https://github.com/xupefei/Locale-Emulator). The managed source is LGPL-3.0 except separately attributed components; see `COPYING` and `COPYING.LESSER`. Corresponding legacy core source and its licenses are linked in `Core/manifest.json` and retained under `Core/source-evidence`.

Historical `LEContextMenuHandler` source includes code from Microsoft's All-In-One Code Framework under the Microsoft Public License. Existing flat alphabet icon assets retain their original attribution to [graphicex](https://graphicex.com/icon-and-logo/15983-flat-alphabet-in-9-colors-with-long-shadow-6913875.html). Preserve these notices when distributing source or binaries.
