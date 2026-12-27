using System;
using System.Diagnostics;
using System.IO;
using System.Security.Principal;

namespace LECommonLibrary;

public static class SystemHelper
{
    public static bool Is64BitOS() => Environment.Is64BitOperatingSystem;
    public static string EnsureAbsolutePath(string path) => Path.GetFullPath(path);
    public static bool IsAdministrator()
    {
        using var identity = WindowsIdentity.GetCurrent();
        return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator);
    }
    public static Process StartApplication(string executable, params string[] arguments)
    {
        var start = new ProcessStartInfo(executable) { UseShellExecute = false, WorkingDirectory = AppPaths.InstallDirectory };
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        return Process.Start(start) ?? throw new InvalidOperationException("The application could not be started.");
    }
}
