using System;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Threading.Tasks;

namespace LECommonLibrary;

public static class ProfileSaveBroker
{
    public static Task SaveElevatedAsync(string path, LEProfile profile) => SaveAsync(path, profile, true);

    // The signed, statically linked native worker is the only privileged helper.
    // Elevating a multi-file managed app from a writable per-user install would also trust writable managed DLLs.
    public static async Task SaveAsync(string path, LEProfile profile, bool elevated)
    {
        LEConfig.ValidateProfile(profile);
        if (!Path.IsPathFullyQualified(path) || !path.EndsWith(".le.config", StringComparison.OrdinalIgnoreCase) || path.IndexOf(':', 2) >= 0)
            throw new ArgumentException("The save helper only accepts an absolute .le.config file path.");
        using var workerImage = new FileStream(AppPaths.Worker, FileMode.Open, FileAccess.Read, FileShare.Read);
        var name = "LocaleEmulator-Save-" + Guid.NewGuid().ToString("N");
        using var server = LocalPipe.CreateServer(name);
        var start = new ProcessStartInfo(AppPaths.Worker) { UseShellExecute = elevated, WorkingDirectory = Path.GetDirectoryName(AppPaths.Worker), WindowStyle = ProcessWindowStyle.Hidden };
        if (elevated) start.Verb = "runas";
        start.ArgumentList.Add("--save-profile"); start.ArgumentList.Add("--pipe"); start.ArgumentList.Add(name);
        start.ArgumentList.Add("--parent-pid"); start.ArgumentList.Add(Environment.ProcessId.ToString(System.Globalization.CultureInfo.InvariantCulture));
        using var helper = Process.Start(start) ?? throw new InvalidOperationException("The profile save helper could not be started.");
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(30));
        var connecting = server.WaitForConnectionAsync(timeout.Token);
        var exited = helper.WaitForExitAsync(timeout.Token);
        if (await Task.WhenAny(connecting, exited) == exited && !server.IsConnected) throw new IOException($"The profile save helper exited before connecting (exit {helper.ExitCode}).");
        await connecting; LocalPipe.ValidateClient(server, helper.Id);
        await WorkerProtocol.WriteAsync(server, WorkerMessage.SaveProfile, WorkerProtocol.EncodeProfileSave(path, profile), timeout.Token);
        var result = await WorkerProtocol.ReadAsync(server, timeout.Token);
        if (result.Kind == WorkerMessage.Failed) throw new IOException(WorkerProtocol.ReadFailure(result.Payload));
        if (result.Kind != WorkerMessage.Completed || result.Payload.Length != 4 || BitConverter.ToUInt32(result.Payload) != 0)
            throw new InvalidDataException("The profile save helper returned an invalid result.");
        await helper.WaitForExitAsync(timeout.Token);
        if (helper.ExitCode != 0) throw new IOException("The profile save helper did not exit successfully.");
    }
}
