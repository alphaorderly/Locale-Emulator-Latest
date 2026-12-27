using System;
using System.IO;
using System.Linq;

namespace LECommonLibrary;

public enum LauncherAction { Help, Global, Manage, DefaultProfile, ApplicationProfile, GlobalProfile }

public sealed record LauncherCommand(LauncherAction Action, string TargetPath, string ProfileGuid, string[] Arguments)
{
    public static LauncherCommand Parse(string[] arguments)
    {
        ArgumentNullException.ThrowIfNull(arguments);
        if (arguments.Length == 0) return new(LauncherAction.Help, null, null, []);
        if (arguments[0] == "-global") return new(LauncherAction.Global, null, null, []);
        var action = arguments[0] switch
        {
            "-manage" => LauncherAction.Manage,
            "-run" => LauncherAction.ApplicationProfile,
            "-runas" => LauncherAction.GlobalProfile,
            _ when arguments[0].StartsWith('-') => throw new ArgumentException("Unknown Locale Emulator option."),
            _ => LauncherAction.DefaultProfile
        };
        var pathIndex = action == LauncherAction.GlobalProfile ? 2 : action == LauncherAction.DefaultProfile ? 0 : 1;
        if (arguments.Length <= pathIndex) throw new ArgumentException("Required command line arguments are missing.");
        if (string.IsNullOrWhiteSpace(arguments[pathIndex])) throw new ArgumentException("The target application path is empty.");
        var guid = action == LauncherAction.GlobalProfile ? arguments[1] : null;
        if (guid != null && !Guid.TryParse(guid, out _)) throw new ArgumentException("The selected profile GUID is invalid.");
        return new(action, Path.GetFullPath(arguments[pathIndex]), guid, arguments.Skip(pathIndex + 1).ToArray());
    }
}
