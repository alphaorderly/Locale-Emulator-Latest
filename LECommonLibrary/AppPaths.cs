using System;
using System.IO;

namespace LECommonLibrary;

public static class AppPaths
{
    public static string InstallDirectory => AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar);
    public static string UserDirectory => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Locale Emulator");
    public static string GlobalConfig => Path.Combine(UserDirectory, "LEConfig.xml");
    public static string Worker => Path.Combine(InstallDirectory, "x86", "LEWorker.exe");
    public static string Application(string name) => Path.Combine(InstallDirectory, name);
}
