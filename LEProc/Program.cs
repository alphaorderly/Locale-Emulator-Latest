using System;
using System.ComponentModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows.Forms;
using LECommonLibrary;

namespace LEProc;

internal static class Program
{
    [STAThread]
    private static int Main(string[] arguments)
    {
        try { return RunAsync(arguments).GetAwaiter().GetResult(); }
        catch (Win32Exception e) when (e.NativeErrorCode == 1223) { return 5; }
        catch (Exception e) when (e is ArgumentException or InvalidOperationException or IOException or UnauthorizedAccessException
            or Win32Exception or NotSupportedException or TimeoutException)
        {
            MessageBox.Show(e.Message, "Locale Emulator " + GlobalHelper.GetLEVersion(), MessageBoxButtons.OK, MessageBoxIcon.Error);
            return 1;
        }
    }

    private static async Task<int> RunAsync(string[] arguments)
    {
        var command = LauncherCommand.Parse(arguments);
        if (command.Action == LauncherAction.Help)
        {
            MessageBox.Show("LEProc.exe path [args]\nLEProc.exe -run path [args]\nLEProc.exe -runas guid path [args]\nLEProc.exe -manage path\nLEProc.exe -global", "Locale Emulator");
            return 0;
        }
        if (command.Action == LauncherAction.Global) { using var manager = SystemHelper.StartApplication(AppPaths.Application("LEGUI.exe")); return 0; }
        if (command.Action == LauncherAction.Manage)
        {
            using var editor = SystemHelper.StartApplication(AppPaths.Application("LEGUI.exe"), command.TargetPath + ".le.config");
            return 0;
        }
        LEConfig.CheckGlobalConfigFile(true);
        var path = command.TargetPath;
        LEProfile profile;
        switch (command.Action)
        {
            case LauncherAction.GlobalProfile:
                profile = LEConfig.GetProfiles().FirstOrDefault(p => Guid.Parse(p.Guid) == Guid.Parse(command.ProfileGuid));
                if (profile.Guid == null) throw new InvalidOperationException("The selected global profile no longer exists.");
                break;
            case LauncherAction.ApplicationProfile:
                if (!File.Exists(path)) throw new FileNotFoundException("Target application was not found.", path);
                var own = LEConfig.GetProfiles(path + ".le.config");
                if (own.Length == 0)
                {
                    using var editor = SystemHelper.StartApplication(AppPaths.Application("LEGUI.exe"), path + ".le.config");
                    return 0;
                }
                profile = own[0];
                break;
            default:
                profile = ProfileResolver.ResolveDefault(path);
                break;
        }
        if (profile.RunWithSuspend && MessageBox.Show("The application will start suspended. Attach a debugger to resume it, or stop it with Task Manager.",
                "Locale Emulator Debug Mode", MessageBoxButtons.YesNo, MessageBoxIcon.Information) != DialogResult.Yes) return 0;
        var request = LaunchService.BuildRequest(path, profile, command.Arguments);
        // Update failure must never prevent an application from starting.
        try { using var updater = SystemHelper.StartApplication(AppPaths.Application("LEUpdater.exe"), "schedule"); }
        catch (Exception e) when (e is IOException or Win32Exception or InvalidOperationException) { System.Diagnostics.Trace.WriteLine(e.Message); }
        var result = await LaunchService.RunAsync(request, profile.RunAsAdmin);
        if (result.Status != 0) throw new InvalidOperationException($"The native core could not start the application (NTSTATUS 0x{result.Status:X8}).");
        return unchecked((int)(result.ExitCode ?? 0));
    }

}
