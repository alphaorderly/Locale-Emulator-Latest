using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace LECommonLibrary;

internal sealed partial class NativeStandardStreams
{
    private static readonly uint[] Identifiers = [unchecked((uint)-10), unchecked((uint)-11), unchecked((uint)-12)];
    private readonly IntPtr[] handles = new IntPtr[3];
    internal bool Redirected { get; private set; }
    internal uint ConsoleMask { get; private set; }
    internal ulong Input => AsUnsigned(handles[0]);
    internal ulong Output => AsUnsigned(handles[1]);
    internal ulong Error => AsUnsigned(handles[2]);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    private static partial IntPtr GetStdHandle(uint identifier);
    [LibraryImport("kernel32.dll", SetLastError = true)]
    private static partial uint GetFileType(IntPtr handle);
    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool GetConsoleMode(IntPtr handle, out uint mode);
    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool SetStdHandle(uint identifier, IntPtr handle);

    internal static NativeStandardStreams Capture()
    {
        var streams = new NativeStandardStreams();
        for (var index = 0; index < Identifiers.Length; index++)
        {
            var handle = GetStdHandle(Identifiers[index]);
            if (handle == IntPtr.Zero || handle == new IntPtr(-1)) continue;
            var type = GetFileType(handle) & 0x7fff;
            if (type == 0) continue;
            streams.handles[index] = handle;
            var console = GetConsoleMode(handle, out _);
            streams.Redirected |= !console; // Includes files, pipes and character devices such as NUL.
            if (console) streams.ConsoleMask |= 1u << index;
        }
        return streams;
    }

    internal void RestoreAfterConsoleAttach()
    {
        if (!Redirected) return;
        for (var index = 0; index < handles.Length; index++)
            if (handles[index] != IntPtr.Zero && !SetStdHandle(Identifiers[index], handles[index]))
                throw new Win32Exception(Marshal.GetLastPInvokeError());
    }

    private static ulong AsUnsigned(IntPtr value) => unchecked((ulong)value.ToInt64());
}
