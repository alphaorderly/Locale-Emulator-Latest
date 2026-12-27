using System;
using System.IO;

namespace LECommonLibrary;

public static class GlobalHelper
{
    public static string GetLEVersion() => typeof(GlobalHelper).Assembly.GetName().Version?.ToString(3) ?? "3.1.0";
    public static bool CheckCoreDLLs() => File.Exists(AppPaths.Worker) && File.Exists(Path.Combine(AppPaths.InstallDirectory, "x86", "LoaderDll.dll"))
        && File.Exists(Path.Combine(AppPaths.InstallDirectory, "x86", "LocaleEmulator.dll")) && File.Exists(Path.Combine(AppPaths.InstallDirectory, "x86", "core.sha256"));
}
