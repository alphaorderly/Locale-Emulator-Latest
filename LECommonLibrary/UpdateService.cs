using System;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace LECommonLibrary;

public sealed record AvailableUpdate(Version Version, string Tag, string Note, Uri ReleasePage);
public sealed record UpdateState(DateTimeOffset? LastSuccessUtc, DateTimeOffset? LastAttemptUtc);

public sealed class UpdateService
{
    public const string Repository = "alphaorderly/Locale-Emulator-Latest";
    public const int MaximumResponseBytes = 1024 * 1024;
    private static readonly HttpClient SharedClient = CreateClient();
    private readonly HttpClient client;
    private readonly TimeProvider clock;
    private readonly string statePath;

    public UpdateService(HttpClient client = null, TimeProvider clock = null, string statePath = null)
    { this.client = client ?? SharedClient; this.clock = clock ?? TimeProvider.System; this.statePath = statePath ?? Path.Combine(AppPaths.UserDirectory, "update-state.json"); }

    private static HttpClient CreateClient()
    {
        var client = new HttpClient(new HttpClientHandler { AllowAutoRedirect = false }) { Timeout = TimeSpan.FromSeconds(10) };
        client.DefaultRequestHeaders.UserAgent.ParseAdd("LocaleEmulator/" + GlobalHelper.GetLEVersion());
        client.DefaultRequestHeaders.Accept.ParseAdd("application/vnd.github+json");
        return client;
    }

    public bool IsDue(UpdateState state)
    {
        var now = clock.GetUtcNow();
        return (!state.LastSuccessUtc.HasValue || now - state.LastSuccessUtc.Value >= TimeSpan.FromDays(7))
            && (!state.LastAttemptUtc.HasValue || now - state.LastAttemptUtc.Value >= TimeSpan.FromHours(1));
    }

    public async Task<AvailableUpdate> CheckAsync(Version current, bool scheduled, CancellationToken token = default)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(statePath));
        FileStream gate;
        try { gate = new FileStream(statePath + ".lock", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None, 1, FileOptions.DeleteOnClose); }
        catch (IOException) { return null; } // Another checker already owns the user cache.
        using (gate)
        {
            var state = ReadState();
            if (scheduled && !IsDue(state)) return null;
            var attempt = clock.GetUtcNow();
            SaveState(state with { LastAttemptUtc = attempt });
            using var download = CancellationTokenSource.CreateLinkedTokenSource(token);
            var maximum = TimeSpan.FromSeconds(10);
            download.CancelAfter(client.Timeout == Timeout.InfiniteTimeSpan || client.Timeout > maximum ? maximum : client.Timeout);
            var downloadToken = download.Token;
            using var response = await client.GetAsync($"https://api.github.com/repos/{Repository}/releases/latest", HttpCompletionOption.ResponseHeadersRead, downloadToken);
            if (response.StatusCode == HttpStatusCode.NotFound) { SaveState(new(attempt, attempt)); return null; }
            response.EnsureSuccessStatusCode();
            if (response.Content.Headers.ContentLength > MaximumResponseBytes) throw new InvalidDataException("Update response is too large.");
            using var source = await response.Content.ReadAsStreamAsync(downloadToken);
            using var content = new MemoryStream();
            var buffer = new byte[4096];
            int count;
            while ((count = await source.ReadAsync(buffer, downloadToken)) != 0)
            {
                if (content.Length + count > MaximumResponseBytes) throw new InvalidDataException("Update response is too large.");
                content.Write(buffer, 0, count);
            }
            var update = ParseRelease(content.ToArray(), current);
            SaveState(new(clock.GetUtcNow(), attempt));
            return update;
        }
    }

    public static AvailableUpdate ParseRelease(byte[] json, Version current)
    {
        using var document = JsonDocument.Parse(json, new JsonDocumentOptions { MaxDepth = 16 });
        var root = document.RootElement;
        if (root.GetProperty("draft").GetBoolean() || root.GetProperty("prerelease").GetBoolean()) return null;
        var tag = root.GetProperty("tag_name").GetString();
        if (tag == null || tag.Length > 64 || !Version.TryParse(tag.StartsWith('v') ? tag[1..] : tag, out var version))
            throw new InvalidDataException("Invalid release version.");
        static Version Normalize(Version value) => new(value.Major, value.Minor, Math.Max(0, value.Build), Math.Max(0, value.Revision));
        if (Normalize(version) <= Normalize(current)) return null;
        var note = root.TryGetProperty("body", out var body) ? body.GetString() ?? "" : "";
        if (note.Length > 2000) note = note[..2000];
        return new(version, tag, note, new Uri($"https://github.com/{Repository}/releases/tag/{Uri.EscapeDataString(tag)}"));
    }

    private UpdateState ReadState()
    {
        try
        {
            if (!File.Exists(statePath) || new FileInfo(statePath).Length > 4096) return new(null, null);
            return JsonSerializer.Deserialize<UpdateState>(File.ReadAllText(statePath)) ?? new(null, null);
        }
        catch (JsonException) { return new(null, null); }
    }
    private void SaveState(UpdateState state)
    {
        var temporary = statePath + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try { File.WriteAllText(temporary, JsonSerializer.Serialize(state)); File.Move(temporary, statePath, true); }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }
}
