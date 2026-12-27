# Native Explorer context menu

`LEContextMenuNative.vcxproj` replaces the managed Explorer extension with an x64
COM DLL using `IShellExtInit` and `IContextMenu`. It deliberately uses the legacy
Windows 11 menu, available through **Show more options**. No CLR, network client,
configuration writer, or elevation request runs inside Explorer.

Build with Visual Studio 2022 C++ tools and Windows SDK 10.0.26100.0:

```powershell
msbuild LEContextMenuNative/LEContextMenuTests.vcxproj /m /p:Configuration=Release /p:Platform=x64
artifacts/native/shell/Release/LEContextMenuTests.exe artifacts/native/shell/Release/LEContextMenuHandler.dll
```

The default toolset is `v143`; pass `/p:PlatformToolset=v145` with Visual Studio
2026. The runtime is statically linked (`/MT`) and the build enables `/W4 /WX`,
SDL checks, control-flow guard, ASLR, and DEP. The test executable checks bounded
XML and DTD rejection, Unicode profile labels, argument round trips, PE validation,
menu command ranges, invalid verbs, long HDROP paths, 100/150/200% icon dimensions,
COM unload lifetime, and zero net GDI growth after 256 menu lifecycles.

## Installation contract

Install the DLL to `<install-root>\shell\<version>\LEContextMenuHandler.dll`, the
launcher to `<install-root>\LEProc.exe`, and the existing language XML dictionaries
to `<install-root>\Lang`. The DLL finds the root by walking three parents from its
own module filename; relocating it outside this layout is unsupported.

The installer chooses the **64-bit registry view**, using either HKCU or HKLM:

```text
Software\Classes\CLSID\{C52B9871-E5E9-41FD-B84D-C5ACADBEC7AE}
    (Default) = Locale Emulator
    InprocServer32
        (Default) = <absolute versioned DLL path>
        ThreadingModel = Apartment
Software\Classes\*\shellex\ContextMenuHandlers\LocaleEmulator
    (Default) = {C52B9871-E5E9-41FD-B84D-C5ACADBEC7AE}
```

Only `DllGetClassObject` and `DllCanUnloadNow` are exported. Registration is
explicitly owned by the installer; there are no `DllRegisterServer` entry points.
Notify the Shell with `SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr,
nullptr)` after changing registration. Preserve the former registration until the
new files have been verified, and remove only registration that still points to
this installation during uninstall.

Global profiles are read from `%LocalAppData%\Locale Emulator\LEConfig.xml`, with
no fallback that would silently overwrite or recreate a corrupt configuration.
Missing/invalid configuration leaves the built-in Run/Manage menu available.
Before registration, packaging must arrange first-user configuration migration
through the managed application. Profile GUIDs and MainMenu placement are retained.
XML files are read into a bounded 1 MiB memory stream, with a maximum depth of 16
and 1024 profiles. DTDs and external resolvers are prohibited. Locale lookup tries
the current Windows UI culture, then its language, then embedded English labels.

The handler only offers menus for a single x86 PE executable or a document whose
default Windows association points to an x86 executable. Windows system
associations are mapped from System32 to an existing x86 SysWOW64 executable when
possible. All command IDs stay inside the host's assigned range; submenu headers
and separators consume no command IDs. Windows argument quoting is used when the
handler starts the launcher with an explicit executable path.

Clean-VM installation and Explorer interaction tests remain separate from the
in-process regression suite; the suite does not register the DLL on the host.
