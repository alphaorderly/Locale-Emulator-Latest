using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Pipes;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using LECommonLibrary;
using Microsoft.Win32.SafeHandles;

internal static partial class Program
{
    [LibraryImport("shell32.dll", EntryPoint = "CommandLineToArgvW", StringMarshalling = StringMarshalling.Utf16)]
    private static partial IntPtr ParseArguments(string text, out int count);
    [LibraryImport("kernel32.dll")]
    private static partial IntPtr LocalFree(IntPtr pointer);
    [LibraryImport("kernel32.dll", EntryPoint = "CreateFileW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    private static partial SafeFileHandle OpenDevice(string name, uint access, uint share, IntPtr security, uint creation, uint flags, IntPtr template);
    [LibraryImport("kernel32.dll")]
    private static partial IntPtr GetStdHandle(uint identifier);
    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool SetStdHandle(uint identifier, IntPtr handle);
    private static readonly List<(string Name, Func<Task> Run)> Cases = [];
    private static string scratch;

    private static void Case(string name, Action run) => Cases.Add((name, () => { run(); return Task.CompletedTask; }));
    private static void AsyncCase(string name, Func<Task> run) => Cases.Add((name, run));
    private static void Assert(bool condition, string message = "Assertion failed") { if (!condition) throw new Exception(message); }
    private static void Throws<T>(Action run) where T : Exception { try { run(); } catch (T) { return; } throw new Exception($"Expected {typeof(T).Name}"); }
    private static async Task ThrowsAsync<T>(Func<Task> run) where T : Exception { try { await run(); } catch (T) { return; } throw new Exception($"Expected {typeof(T).Name}"); }
    private static string FilePath(string name) => Path.Combine(scratch, name);
    private static LEProfile Profile(string name = "Japanese") { var value = new LEProfile(true); value.Name = name; return value; }

    private static string[] Argv(string line)
    {
        var pointer = ParseArguments(line, out var count);
        if (pointer == IntPtr.Zero) throw new Exception("CommandLineToArgvW failed");
        try { return Enumerable.Range(0, count).Select(i => Marshal.PtrToStringUni(Marshal.ReadIntPtr(pointer, i * IntPtr.Size))).ToArray(); }
        finally { LocalFree(pointer); }
    }

    private static async Task<int> Main(string[] args)
    {
        if (args.Length == 3 && (args[0] == "--stdio-probe" || args[0] == "--nul-probe"))
        {
            var identifiers = new[] { unchecked((uint)-10), unchecked((uint)-11), unchecked((uint)-12) };
            var previous = identifiers.Select(GetStdHandle).ToArray();
            SafeFileHandle nullOutput = null;
            try
            {
                if (args[0] == "--nul-probe")
                {
                    nullOutput = OpenDevice("NUL", 0x40000000, 3, IntPtr.Zero, 3, 0x80, IntPtr.Zero);
                    Assert(!nullOutput.IsInvalid && SetStdHandle(identifiers[0], IntPtr.Zero)
                        && SetStdHandle(identifiers[1], nullOutput.DangerousGetHandle()) && SetStdHandle(identifiers[2], IntPtr.Zero));
                    var streamsType = typeof(LEConfig).Assembly.GetType("LECommonLibrary.NativeStandardStreams", true);
                    var streams = streamsType.GetMethod("Capture", System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.NonPublic).Invoke(null, null);
                    Assert((bool)streamsType.GetProperty("Redirected", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic).GetValue(streams), "NUL must use the redirected launch path.");
                }
                var profile = Profile(); profile.IsAdvancedRedirection = true;
                var request = LaunchService.BuildRequest(args[1], profile, [args[2], "--io-probe"]);
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(20));
                var result = await LaunchService.RunAsync(request, false, timeout.Token);
                return result.Status == 0 && result.ExitCode == 0 ? 0 : 1;
            }
            finally
            {
                for (var index = 0; index < identifiers.Length; index++) SetStdHandle(identifiers[index], previous[index]);
                nullOutput?.Dispose();
            }
        }
        scratch = Path.Combine(Path.GetTempPath(), "locale-modern-tests-" + Guid.NewGuid().ToString("N")); Directory.CreateDirectory(scratch);
        var originalConfig = LEConfig.GlobalConfigPath;
        RegisterCases();
        if (args.Length != 0)
        {
            if (args[0] != "--integration" || (args.Length != 1 && args.Length != 3))
            {
                Console.Error.WriteLine("Usage: LocaleEmulator.Tests [--integration [worker-directory probe-executable]]");
                return 2;
            }
            RegisterIntegrationCases(args.Length == 3 ? args[1] : null, args.Length == 3 ? args[2] : null);
        }
        var failures = 0;
        foreach (var test in Cases)
        {
            try { await test.Run(); Console.WriteLine("PASS " + test.Name); }
            catch (Exception error) { failures++; Console.WriteLine("FAIL " + test.Name + ": " + error); }
        }
        LEConfig.GlobalConfigPath = originalConfig;
        Console.WriteLine($"{Cases.Count - failures}/{Cases.Count} managed regression scenarios passed. Evidence: {scratch}");
        return failures == 0 ? 0 : 1;
    }

    private static void RegisterCases()
    {
        RegisterAssociationCases();
        Case("Legacy CLI actions, GUID and argument boundaries", () =>
        {
            var target = FilePath("日本語 한국어 game.exe");
            var guid = "F04B3517-454F-41BA-80FC-B018A73F7E41";
            var extra = new[] { "", "space value", "quote\"", @"ending slash\" };
            var direct = LauncherCommand.Parse(new[] { target }.Concat(extra).ToArray());
            Assert(direct.Action == LauncherAction.DefaultProfile && direct.TargetPath == target && direct.Arguments.SequenceEqual(extra));
            var run = LauncherCommand.Parse(new[] { "-run", target }.Concat(extra).ToArray());
            Assert(run.Action == LauncherAction.ApplicationProfile && run.Arguments.SequenceEqual(extra));
            var runas = LauncherCommand.Parse(new[] { "-runas", guid, target }.Concat(extra).ToArray());
            Assert(runas.Action == LauncherAction.GlobalProfile && runas.ProfileGuid == guid && runas.Arguments.SequenceEqual(extra));
            Assert(LauncherCommand.Parse(["-manage", target]).Action == LauncherAction.Manage);
            Assert(LauncherCommand.Parse(["-global"]).Action == LauncherAction.Global);
            Assert(LauncherCommand.Parse([]).Action == LauncherAction.Help);
            foreach (var invalid in new[] { new[] { "-run" }, new[] { "-runas", guid }, new[] { "-manage" }, new[] { "-bad" }, new[] { "" }, new[] { "-runas", "bad", target } })
                Throws<ArgumentException>(() => LauncherCommand.Parse(invalid));
        });
        Case("Windows argument roundtrip", () =>
        {
            var inputs = new[] { "", @"C:\My Files\저장.dat", "tab\tvalue", "quote\"inside", @"spaces and trailing\", "\\\"", "normal", "a\nline" };
            Assert(Argv("probe.exe " + WindowsArguments.Join(inputs)).Skip(1).SequenceEqual(inputs));
            Throws<ArgumentException>(() => WindowsArguments.Quote("bad\0arg"));
        });
        Case("Configured parameters take precedence", () =>
        {
            Assert(WindowsArguments.ForApplication("game.exe", "--configured \"raw value\"", ["--ignored"]) == "game.exe --configured \"raw value\"");
            Assert(Argv(WindowsArguments.ForApplication("game.exe", "", ["", "two words"])).SequenceEqual(new[] { "game.exe", "", "two words" }));
        });
        Case("Association placeholders are quoted and expanded only once", () =>
        {
            var path = @"C:\My Files\file%1%L%*.txt";
            var actual = WindowsArguments.ExpandFileTemplate("/open \"%L\" %*", path, "--arg %1");
            Assert(actual == "/open \"" + path + "\" --arg %1");
            Assert(Argv("handler.exe " + WindowsArguments.ExpandFileTemplate("\"%1\"", path, "")).Last() == path);
        });
        Case("XML roundtrip preserves GUID and every flag", () =>
        {
            var profile = Profile("한국어 & 日本語"); profile.Parameter = "--one \"two words\"\r\n--line\r--last\n";
            profile.RunAsAdmin = profile.RunWithSuspend = profile.IsAdvancedRedirection = profile.ShowInMainMenu = profile.RegionPatch = true;
            var path = FilePath("roundtrip.le.config"); LEConfig.SaveApplicationConfigFile(path, profile);
            var actual = LEConfig.GetProfiles(path).Single(); Assert(actual.Equals(profile));
            actual.Parameter = "changed"; LEConfig.SaveApplicationConfigFile(path, actual);
            Assert(LEConfig.GetProfiles(path).Single().Guid == profile.Guid);
            Assert(LEConfig.GetProfiles(path + ".bak").Single().Parameter == profile.Parameter);
        });
        Case("Legacy XML defaults region patch off and rejects malformed options", () =>
        {
            var path = FilePath("legacy-region.le.config"); var profile = Profile();
            LEConfig.SaveApplicationConfigFile(path, profile);
            var document = System.Xml.Linq.XDocument.Load(path);
            document.Root.Element("Profiles").Element("Profile").Element("RegionPatch").Remove();
            document.Save(path);
            Assert(!LEConfig.GetProfiles(path).Single().RegionPatch && LEConfig.GetProfiles(path).Single().Guid == profile.Guid);
            document.Root.Element("Profiles").Element("Profile").Add(new System.Xml.Linq.XElement("RegionPatch", "invalid"));
            document.Save(path); var before = File.ReadAllBytes(path);
            Assert(LEConfig.LoadProfiles(path).Errors.Length == 1);
            Throws<InvalidDataException>(() => LEConfig.SaveApplicationConfigFile(path, profile));
            Assert(before.SequenceEqual(File.ReadAllBytes(path)));
        });
        Case("Region profile encoding preserves language and every save flag", () =>
        {
            var profile = new LEProfile(true) { Location = "ko-KR", Timezone = "Korea Standard Time", RegionPatch = true,
                RunWithSuspend = true, IsAdvancedRedirection = true, RunAsAdmin = true, ShowInMainMenu = true };
            var request = LaunchService.BuildRequest(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "SysWOW64", "cmd.exe"), profile, []);
            Assert(request.AnsiCodePage == 949 && request.LocaleId == 0x412 && request.LocaleName == "ko-KR" && request.Flags == 31);
            Assert(BinaryPrimitives.ReadUInt32LittleEndian(WorkerProtocol.EncodeRequest(request).AsSpan(16)) == 31);
            Assert(BinaryPrimitives.ReadUInt32LittleEndian(WorkerProtocol.EncodeProfileSave(FilePath("flags.le.config"), profile)) == 63);
        });
        Case("Locked destination reports failure and preserves bytes", () =>
        {
            var path = FilePath("locked.le.config"); var profile = Profile(); LEConfig.SaveApplicationConfigFile(path, profile);
            var before = File.ReadAllBytes(path);
            using (var locked = new FileStream(path, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
                Throws<InvalidDataException>(() => LEConfig.SaveApplicationConfigFile(path, profile));
            Assert(before.SequenceEqual(File.ReadAllBytes(path)));
            Assert(!Directory.EnumerateFiles(scratch, "locked.le.config.*.tmp").Any());
        });
        Case("Damaged XML cannot be replaced with an empty profile set", () =>
        {
            var path = FilePath("damaged.xml"); File.WriteAllText(path, "<LEConfig><broken>");
            var before = File.ReadAllText(path); var loaded = LEConfig.LoadProfiles(path);
            Assert(loaded.Errors.Length != 0 && !loaded.Missing);
            LEConfig.GlobalConfigPath = path; Throws<InvalidDataException>(() => LEConfig.SaveGlobalConfigFile());
            Assert(File.ReadAllText(path) == before);
        });
        Case("DTD and external entities are prohibited", () =>
        {
            var path = FilePath("xxe.xml"); File.WriteAllText(path, "<!DOCTYPE LEConfig [<!ENTITY x SYSTEM 'file:///C:/Windows/win.ini'>]><LEConfig><Profiles>&x;</Profiles></LEConfig>");
            Assert(LEConfig.LoadProfiles(path).Errors.Length != 0);
        });
        Case("Valid profiles and record errors are both returned", () =>
        {
            var path = FilePath("partial.xml"); LEConfig.SaveApplicationConfigFile(path, Profile());
            var document = System.Xml.Linq.XDocument.Load(path); document.Root.Element("Profiles").Add(new System.Xml.Linq.XElement("Profile", new System.Xml.Linq.XAttribute("Name", "invalid")));
            document.Save(path); var loaded = LEConfig.LoadProfiles(path); Assert(loaded.Profiles.Length == 1 && loaded.Errors.Length == 1);
        });
        Case("GUID aliases cannot silently select a duplicate profile", () =>
        {
            var profile = Profile(); var duplicate = profile; duplicate.Guid = profile.Guid.ToUpperInvariant();
            LEConfig.GlobalConfigPath = FilePath("duplicate-guid.xml");
            Throws<InvalidDataException>(() => LEConfig.SaveGlobalConfigFile(profile, duplicate));
            Assert(!File.Exists(LEConfig.GlobalConfigPath));
        });
        Case("Migration does not rewrite the source or existing user config", () =>
        {
            var legacy = FilePath("legacy.xml"); var profile = Profile(); LEConfig.SaveApplicationConfigFile(legacy, profile);
            var original = File.ReadAllBytes(legacy); LEConfig.GlobalConfigPath = FilePath("user.xml");
            LEConfig.InitializeGlobalConfig([legacy]); Assert(LEConfig.GetProfiles().Single().Guid == profile.Guid);
            Assert(original.SequenceEqual(File.ReadAllBytes(legacy)));
            var current = Profile("Existing user"); LEConfig.SaveGlobalConfigFile(current);
            LEConfig.InitializeGlobalConfig([legacy]); Assert(LEConfig.GetProfiles().Single().Guid == current.Guid);
        });
        Case("Application, global and Japanese default selection", () =>
        {
            var target = FilePath("game.exe"); LEConfig.GlobalConfigPath = FilePath("selection.xml");
            var global = Profile("global"); LEConfig.SaveGlobalConfigFile(global); Assert(ProfileResolver.ResolveDefault(target).Guid == global.Guid);
            var own = Profile("own"); LEConfig.SaveApplicationConfigFile(target + ".le.config", own); Assert(ProfileResolver.ResolveDefault(target).Guid == own.Guid);
            File.Delete(target + ".le.config"); LEConfig.SaveGlobalConfigFile(); Assert(ProfileResolver.ResolveDefault(target).Location == "ja-JP");
        });
        Case("Worker request byte contract and NUL validation", () =>
        {
            var request = new LaunchRequest(932, 932, 1041, 128, 15, @"C:\日本語\game.exe", "args", @"C:\日本語", "ja-JP", "Tokyo Standard Time");
            var bytes = WorkerProtocol.EncodeRequest(request); Assert(BinaryPrimitives.ReadUInt32LittleEndian(bytes) == 932);
            Assert(BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(16)) == 15);
            Assert(BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(20)) == Encoding.Unicode.GetByteCount(request.ApplicationPath));
            Throws<InvalidDataException>(() => WorkerProtocol.EncodeRequest(request with { CommandLine = "a\0b" }));
            Throws<InvalidDataException>(() => WorkerProtocol.EncodeRequest(request with { Flags = 32 }));
            var redirected = WorkerProtocol.EncodeRedirectedRequest(request, 0x1234, 0x5678, 0x9abc, 1);
            Assert(BinaryPrimitives.ReadUInt64LittleEndian(redirected) == 0x1234 && BinaryPrimitives.ReadUInt64LittleEndian(redirected.AsSpan(16)) == 0x9abc);
            Assert(BinaryPrimitives.ReadUInt32LittleEndian(redirected.AsSpan(24)) == 1 && redirected.AsSpan(28).SequenceEqual(bytes));
            Throws<InvalidDataException>(() => WorkerProtocol.EncodeRedirectedRequest(request, 0, 0, 0, 8));
        });
        AsyncCase("Worker frames reject wrong version, oversized and truncated data", async () =>
        {
            using var valid = new MemoryStream(); await WorkerProtocol.WriteAsync(valid, WorkerMessage.Completed, BitConverter.GetBytes(42u), default); valid.Position = 0;
            var result = await WorkerProtocol.ReadAsync(valid, default); Assert(result.Kind == WorkerMessage.Completed && BitConverter.ToUInt32(result.Payload) == 42);
            var bytes = valid.ToArray(); bytes[4] = 2; await ThrowsAsync<InvalidDataException>(() => WorkerProtocol.ReadAsync(new MemoryStream(bytes), default));
            bytes[4] = 1; BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(8), WorkerProtocol.MaximumPayloadBytes + 1u);
            await ThrowsAsync<InvalidDataException>(() => WorkerProtocol.ReadAsync(new MemoryStream(bytes), default));
            await ThrowsAsync<EndOfStreamException>(() => WorkerProtocol.ReadAsync(new MemoryStream([1, 2]), default));
        });
        AsyncCase("Local pipe rejects unexpected peer PID", async () =>
        {
            var name = "LocaleEmulator-Test-" + Guid.NewGuid().ToString("N"); using var server = LocalPipe.CreateServer(name);
            using var client = new NamedPipeClientStream(".", name, PipeDirection.InOut, PipeOptions.Asynchronous);
            var waiting = server.WaitForConnectionAsync(); await client.ConnectAsync(3000); await waiting;
            LocalPipe.ValidateClient(server, Environment.ProcessId); LocalPipe.ValidateServer(client, Environment.ProcessId);
            Throws<UnauthorizedAccessException>(() => LocalPipe.ValidateClient(server, Environment.ProcessId + 1));
        });
        Case("Week interval crosses month and year correctly", () =>
        {
            var clock = new FakeClock(new DateTimeOffset(2022, 2, 1, 0, 0, 0, TimeSpan.Zero)); var service = new UpdateService(clock: clock);
            Assert(!service.IsDue(new(clock.GetUtcNow().AddDays(-1), null)));
            Assert(service.IsDue(new(clock.GetUtcNow().AddDays(-7), null)));
            clock.Now = new DateTimeOffset(2023, 1, 1, 0, 0, 0, TimeSpan.Zero); Assert(!service.IsDue(new(clock.GetUtcNow().AddDays(-1), null)));
            Assert(!service.IsDue(new(null, clock.GetUtcNow().AddMinutes(-10))));
        });
        Case("Release URLs are constructed from the fixed repository", () =>
        {
            var json = Encoding.UTF8.GetBytes("{\"draft\":false,\"prerelease\":false,\"tag_name\":\"v3.1.0\",\"body\":\"notes\",\"html_url\":\"file:///C:/bad.exe\"}");
            var update = UpdateService.ParseRelease(json, new Version("3.0.0"));
            Assert(update.ReleasePage.AbsoluteUri == "https://github.com/alphaorderly/Locale-Emulator-Latest/releases/tag/v3.1.0");
            Assert(UpdateService.ParseRelease(json, new Version("3.1.0.0")) == null);
            Throws<InvalidDataException>(() => UpdateService.ParseRelease(Encoding.UTF8.GetBytes("{\"draft\":false,\"prerelease\":false,\"tag_name\":\"../../bad\"}"), new Version("3.0")));
        });
        AsyncCase("Update timeout, redirects and oversized responses fail safely", async () =>
        {
            using var redirect = new HttpClient(new StubHandler(() => new HttpResponseMessage(HttpStatusCode.Redirect))) { Timeout = TimeSpan.FromSeconds(1) };
            await ThrowsAsync<HttpRequestException>(() => new UpdateService(redirect, statePath: FilePath("redirect-state.json")).CheckAsync(new Version("3.0"), false));
            using var huge = new HttpClient(new StubHandler(() => new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(new byte[UpdateService.MaximumResponseBytes + 1]) }));
            await ThrowsAsync<InvalidDataException>(() => new UpdateService(huge, statePath: FilePath("huge-state.json")).CheckAsync(new Version("3.0"), false));
            using var never = new HttpClient(new NeverHandler()) { Timeout = TimeSpan.FromMilliseconds(30) };
            await ThrowsAsync<OperationCanceledException>(() => new UpdateService(never, statePath: FilePath("timeout-state.json")).CheckAsync(new Version("3.0"), false));
            using var stalledBody = new HttpClient(new StubHandler(() => new HttpResponseMessage(HttpStatusCode.OK) { Content = new StreamContent(new StalledStream()) })) { Timeout = TimeSpan.FromMilliseconds(30) };
            await ThrowsAsync<OperationCanceledException>(() => new UpdateService(stalledBody, statePath: FilePath("body-timeout-state.json")).CheckAsync(new Version("3.0"), false));
        });
        Case("Windows NLS Japanese, Korean, Chinese codepages", () =>
        {
            Assert(CultureInfo.GetCultureInfo("ja-JP").TextInfo.ANSICodePage == 932);
            Assert(CultureInfo.GetCultureInfo("ko-KR").TextInfo.ANSICodePage == 949);
            Assert(CultureInfo.GetCultureInfo("zh-CN").TextInfo.ANSICodePage == 936);
            Assert(CultureInfo.GetCultureInfo("zh-TW").TextInfo.ANSICodePage == 950);
        });
        Case("Malformed and x64 PE targets are ineligible", () =>
        {
            var invalid = FilePath("invalid.exe"); File.WriteAllBytes(invalid, Encoding.ASCII.GetBytes("MZnot-a-PE"));
            Assert(PEFileReader.GetPEType(invalid) == PEType.Unknown);
            Assert(PEFileReader.GetPEType(Environment.ProcessPath) == PEType.X64);
        });
        Case("WPF global and application editors at 100/150/200 percent DPI", () => GuiSmoke.Run(FilePath("gui-evidence")));
    }

    private static void RegisterIntegrationCases(string workerDirectory, string probe)
    {
        var repository = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "..", "..", ".."));
        workerDirectory = Path.GetFullPath(workerDirectory ?? Path.Combine(repository, "LEWorker", "bin", "Win32", "Release"));
        probe = Path.GetFullPath(probe ?? Path.Combine(workerDirectory, "LEWorker.NativeProbe.exe"));
        var outputWorker = Path.Combine(AppContext.BaseDirectory, "x86"); Directory.CreateDirectory(outputWorker);
        foreach (var name in new[] { "LEWorker.exe", "LoaderDll.dll", "LocaleEmulator.dll", "core.sha256" })
            File.Copy(Path.Combine(workerDirectory, name), Path.Combine(outputWorker, name), true);
        AsyncCase("Managed launcher to real x86 worker and core", async () =>
        {
            var report = FilePath("managed-native-report.txt"); var profile = Profile(); profile.IsAdvancedRedirection = true;
            var request = LaunchService.BuildRequest(probe, profile, [report, "path with spaces", "", "한국어"]);
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(15));
            var result = await LaunchService.RunAsync(request, false, timeout.Token);
            Assert(result.Status == 0 && result.ProcessId != 0 && result.ExitCode == 0);
            var text = File.ReadAllText(report); Assert(text.Contains("ansi=932") && text.Contains("arg1=\n") && text.Contains("arg2=d55cad6dc5b4"));
        });
        AsyncCase("Managed native profile save preserves GUID and escaped text", async () =>
        {
            var path = FilePath("native save.le.config"); var profile = Profile("한국어 & <日本語>"); profile.Parameter = "--quote \"value\"";
            profile.RegionPatch = true;
            await ProfileSaveBroker.SaveAsync(path, profile, false); Assert(LEConfig.GetProfiles(path).Single().Equals(profile));
            var original = File.ReadAllBytes(path); var changed = profile; changed.Parameter = "changed";
            await ProfileSaveBroker.SaveAsync(path, changed, false); Assert(LEConfig.GetProfiles(path).Single().Guid == profile.Guid);
            Assert(original.SequenceEqual(File.ReadAllBytes(path + ".bak")));
            File.WriteAllText(path, "<broken>"); await ThrowsAsync<IOException>(() => ProfileSaveBroker.SaveAsync(path, profile, false));
            Assert(File.ReadAllText(path) == "<broken>");
        });
        AsyncCase("Legacy CLI execution forwards the target exit code", async () =>
        {
            // Invoke the real CLI coordinator with isolated profiles; the test output
            // contains no updater, so this scenario cannot start a network checker.
            Assert(!File.Exists(AppPaths.Application("LEUpdater.exe")), "CLI fixtures must not start an updater.");
            var executable = FilePath("CLI 한국어 日本語 target.exe"); File.Copy(probe, executable);
            var profile = Profile("CLI fixture");
            LEConfig.GlobalConfigPath = FilePath("cli-global.xml"); LEConfig.SaveGlobalConfigFile(profile);
            LEConfig.SaveApplicationConfigFile(executable + ".le.config", profile);
            var coordinator = System.Reflection.Assembly.Load("LEProc").GetType("LEProc.Program", true)
                .GetMethod("RunAsync", System.Reflection.BindingFlags.Static | System.Reflection.BindingFlags.NonPublic);
            foreach (var expected in new[] { 0, 77 })
            {
                var report = FilePath("cli-exit-" + expected + ".txt");
                var arguments = expected == 0 ? new[] { "-run", executable, report } : new[] { "-run", executable, report, "--exit-77" };
                var result = (Task<int>)coordinator.Invoke(null, new object[] { arguments });
                Assert(await result.WaitAsync(TimeSpan.FromSeconds(25)) == expected, "The CLI lost the target exit code.");
                Assert(File.ReadAllText(report).Contains("ansi=932") && File.Exists(report + ".tls"));
            }
        });
        AsyncCase("Console stdin stdout and stderr survive the native core boundary", async () =>
        {
            var report = FilePath("redirected-console-report.txt");
            var start = new ProcessStartInfo(Environment.ProcessPath)
            {
                UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
                StandardInputEncoding = new UTF8Encoding(false), StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
            };
            if (Path.GetFileNameWithoutExtension(Environment.ProcessPath).Equals("dotnet", StringComparison.OrdinalIgnoreCase))
                start.ArgumentList.Add(typeof(Program).Assembly.Location);
            foreach (var argument in new[] { "--stdio-probe", probe, report }) start.ArgumentList.Add(argument);
            using var child = Process.Start(start) ?? throw new Exception("The console regression launcher did not start.");
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(25));
            var stdout = child.StandardOutput.ReadToEndAsync(timeout.Token);
            var stderr = child.StandardError.ReadToEndAsync(timeout.Token);
            await child.StandardInput.WriteLineAsync("locale redirected stdin 한국어 日本語"); child.StandardInput.Close();
            try { await child.WaitForExitAsync(timeout.Token); }
            catch { if (!child.HasExited) child.Kill(); throw; }
            Assert(child.ExitCode == 0, await stderr);
            Assert((await stdout).Contains("native stdout marker") && !(await stdout).Contains("native stderr marker"));
            Assert((await stderr).Contains("native stderr marker") && !(await stderr).Contains("native stdout marker"));
            var text = File.ReadAllText(report);
            Assert(text.Contains("stdin=locale redirected stdin 한국어 日本語") && text.Contains("stdoutSuccess=1") && text.Contains("stderrSuccess=1"));
            Assert(text.Contains("ansi=932") && text.Contains("userLcid=1041") && text.Contains("bias=-540"));
        });
        AsyncCase("A NUL-only redirect retains output suppression", async () =>
        {
            var report = FilePath("nul-console-report.txt");
            var start = new ProcessStartInfo(Environment.ProcessPath)
            { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
            if (Path.GetFileNameWithoutExtension(Environment.ProcessPath).Equals("dotnet", StringComparison.OrdinalIgnoreCase))
                start.ArgumentList.Add(typeof(Program).Assembly.Location);
            foreach (var argument in new[] { "--nul-probe", probe, report }) start.ArgumentList.Add(argument);
            using var child = Process.Start(start) ?? throw new Exception("The NUL regression launcher did not start.");
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(25));
            var stdout = child.StandardOutput.ReadToEndAsync(timeout.Token);
            var stderr = child.StandardError.ReadToEndAsync(timeout.Token);
            try { await child.WaitForExitAsync(timeout.Token); }
            catch { if (!child.HasExited) child.Kill(); throw; }
            Assert(child.ExitCode == 0, await stderr);
            Assert((await stdout).Length == 0 && (await stderr).Length == 0, "A suppressed stream leaked target output.");
            var text = File.ReadAllText(report);
            Assert(text.Contains("stdoutConsole=0") && text.Contains("stdoutSuccess=1") && text.Contains("stderrSuccess=1"));
        });
    }

    private sealed class FakeClock(DateTimeOffset now) : TimeProvider { public DateTimeOffset Now = now; public override DateTimeOffset GetUtcNow() => Now; }
    private sealed class StubHandler(Func<HttpResponseMessage> response) : HttpMessageHandler
    { protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token) => Task.FromResult(response()); }
    private sealed class NeverHandler : HttpMessageHandler
    { protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token) { await Task.Delay(Timeout.Infinite, token); throw new Exception("unreachable"); } }
    private sealed class StalledStream : Stream
    {
        public override bool CanRead => true; public override bool CanSeek => false; public override bool CanWrite => false;
        public override long Length => throw new NotSupportedException(); public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }
        public override void Flush() { } public override int Read(byte[] b, int o, int n) => throw new NotSupportedException();
        public override async ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken token = default) { await Task.Delay(Timeout.Infinite, token); return 0; }
        public override long Seek(long o, SeekOrigin s) => throw new NotSupportedException(); public override void SetLength(long n) => throw new NotSupportedException();
        public override void Write(byte[] b, int o, int n) => throw new NotSupportedException();
    }
}
