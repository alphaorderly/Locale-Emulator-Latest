using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;

namespace LECommonLibrary;

public sealed record LaunchResult(uint Status, uint ProcessId, uint? ExitCode);

public static partial class LaunchService
{
    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool GetNamedPipeClientProcessId(SafePipeHandle pipe, out uint processId);
    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool AttachConsole(uint processId);

    public static LaunchRequest BuildRequest(string path, LEProfile profile, IEnumerable<string> arguments)
    {
        LEConfig.ValidateProfile(profile);
        path = Path.GetFullPath(path);
        if (!File.Exists(path)) throw new FileNotFoundException("Target application was not found.", path);
        var executable = path;
        var command = WindowsArguments.ForApplication(path, profile.Parameter, arguments);
        if (!Path.GetExtension(path).Equals(".exe", StringComparison.OrdinalIgnoreCase))
        {
            var association = AssociationReader.GetAssociatedProgram(Path.GetExtension(path))
                ?? throw new InvalidOperationException("No supported application is associated with this file.");
            executable = association[0];
            var system32 = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "System32") + Path.DirectorySeparatorChar;
            if (executable.StartsWith(system32, StringComparison.OrdinalIgnoreCase))
                executable = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "SysWOW64", executable[system32.Length..]);
            // %1 may already be surrounded by quotes in the registered template.
            var template = WindowsArguments.ExpandFileTemplate(association[1], path,
                string.IsNullOrEmpty(profile.Parameter) ? WindowsArguments.Join(arguments) : profile.Parameter);
            command = WindowsArguments.Quote(executable) + " " + template;
        }
        if (PEFileReader.GetPEType(executable) != PEType.X32) throw new NotSupportedException("Locale Emulator supports 32-bit x86 target applications only.");
        if (command.Length >= 32767) throw new ArgumentException("The command line is too long.");
        var culture = CultureInfo.GetCultureInfo(profile.Location);
        var info = culture.TextInfo;
        uint flags = (profile.IsAdvancedRedirection ? 1u : 0u) | (profile.RedirectRegistry ? 2u : 0u)
            | (profile.IsAdvancedRedirection ? 4u : 0u) | (profile.RunWithSuspend ? 8u : 0u) | (profile.RegionPatch ? 16u : 0u);
        return new((uint)info.ANSICodePage, (uint)info.OEMCodePage, (uint)info.LCID, Charset(info.ANSICodePage), flags,
            executable, command, Path.GetDirectoryName(path), info.CultureName, profile.Timezone);
    }

    private static uint Charset(int codepage) => codepage switch
    { 932 => 128, 936 => 134, 949 => 129, 950 => 136, 874 => 222, 1250 => 238, 1251 => 204, 1253 => 161,
      1254 => 162, 1255 => 177, 1256 => 178, 1257 => 186, 1258 => 163, _ => 0 };

    public static async Task<LaunchResult> RunAsync(LaunchRequest request, bool administrator, CancellationToken token = default)
    {
        if (!GlobalHelper.CheckCoreDLLs()) throw new FileNotFoundException("The x86 worker, core DLLs or verified core.sha256 manifest are missing. Reinstall Locale Emulator.");
        // Keep the consented executable fixed while an elevated worker may spawn its bridge.
        using var workerImage = new FileStream(AppPaths.Worker, FileMode.Open, FileAccess.Read, FileShare.Read);
        var name = "LocaleEmulator-" + Guid.NewGuid().ToString("N");
        using var pipe = LocalPipe.CreateServer(name);
        var streams = NativeStandardStreams.Capture();
        AttachConsole(uint.MaxValue);
        streams.RestoreAfterConsoleAttach();
        // Attaching can supply previously absent console streams beside a redirected stream.
        streams = NativeStandardStreams.Capture();
        var start = new ProcessStartInfo(AppPaths.Worker) { UseShellExecute = administrator, WorkingDirectory = Path.GetDirectoryName(AppPaths.Worker), WindowStyle = ProcessWindowStyle.Hidden };
        if (administrator) start.Verb = "runas";
        start.ArgumentList.Add("--pipe"); start.ArgumentList.Add(name);
        start.ArgumentList.Add("--parent-pid"); start.ArgumentList.Add(Environment.ProcessId.ToString(CultureInfo.InvariantCulture));
        using var worker = Process.Start(start) ?? throw new InvalidOperationException("Worker could not be started.");
        using var startup = CancellationTokenSource.CreateLinkedTokenSource(token); startup.CancelAfter(TimeSpan.FromSeconds(30));
        try
        {
            var connection = pipe.WaitForConnectionAsync(startup.Token);
            var exited = worker.WaitForExitAsync(startup.Token);
            if (await Task.WhenAny(connection, exited) == exited && !pipe.IsConnected)
                throw new IOException($"Worker exited before connecting (exit {worker.ExitCode}).");
            await connection;
            LocalPipe.ValidateClient(pipe, worker.Id);
            var kind = streams.Redirected ? WorkerMessage.RedirectedRequest : WorkerMessage.Request;
            var payload = streams.Redirected ? WorkerProtocol.EncodeRedirectedRequest(request, streams.Input, streams.Output, streams.Error, streams.ConsoleMask) : WorkerProtocol.EncodeRequest(request);
            await WorkerProtocol.WriteAsync(pipe, kind, payload, startup.Token);
            var started = await WorkerProtocol.ReadAsync(pipe, startup.Token);
            if (started.Kind == WorkerMessage.Failed) throw new IOException(WorkerProtocol.ReadFailure(started.Payload));
            if (started.Kind != WorkerMessage.Started || started.Payload.Length != 8) throw new InvalidDataException("Worker did not return a start result.");
            var status = BinaryPrimitives.ReadUInt32LittleEndian(started.Payload);
            var targetPid = BinaryPrimitives.ReadUInt32LittleEndian(started.Payload.AsSpan(4));
            if (status != 0) return new(status, targetPid, null);
            var completed = await WorkerProtocol.ReadAsync(pipe, token);
            if (completed.Kind == WorkerMessage.Failed) throw new IOException(WorkerProtocol.ReadFailure(completed.Payload));
            if (completed.Kind != WorkerMessage.Completed || completed.Payload.Length != 4) throw new InvalidDataException("Worker did not return a completion result.");
            await worker.WaitForExitAsync(token);
            return new(status, targetPid, BinaryPrimitives.ReadUInt32LittleEndian(completed.Payload));
        }
        catch (OperationCanceledException) when (!token.IsCancellationRequested)
        { throw new TimeoutException("The worker did not finish starting within 30 seconds."); }
    }
}
