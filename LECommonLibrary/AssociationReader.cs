using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace LECommonLibrary;

public static unsafe partial class AssociationReader
{
    [LibraryImport("shlwapi.dll", EntryPoint = "AssocQueryStringW", StringMarshalling = StringMarshalling.Utf16)]
    private static partial int AssocQueryString(uint flags, uint kind, string association, string extra, char* output, ref uint length);

    private static string Query(string extension, uint kind)
    {
        uint count = 0;
        var result = AssocQueryString(0, kind, extension, null, null, ref count);
        if (count == 0 || count > 32768) return null;
        var buffer = new char[count];
        fixed (char* value = buffer) result = AssocQueryString(0, kind, extension, null, value, ref count);
        if (result < 0) return null;
        return new string(buffer, 0, Math.Max(0, (int)count - 1));
    }

    public static bool HaveAssociatedProgram(string extension) => GetAssociatedProgram(extension) != null;
    public static string[] GetAssociatedProgram(string extension)
    {
        var executable = Query(extension, 2); // ASSOCSTR_EXECUTABLE
        var command = Query(extension, 1);    // ASSOCSTR_COMMAND
        if (string.IsNullOrEmpty(executable) || string.IsNullOrEmpty(command)) return null;
        // Retain the registered raw command template; executable is queried independently.
        var start = command.StartsWith('"') ? command.IndexOf('"', 1) + 1 : command.IndexOf(' ');
        if (start <= 0) start = command.Length;
        return [Environment.ExpandEnvironmentVariables(executable), command[start..].TrimStart()];
    }
    public static string GetAssociatedIcon(string extension) => Query(extension, 15); // ASSOCSTR_DEFAULTICON
}
