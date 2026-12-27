using System;
using System.Buffers.Binary;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace LECommonLibrary;

public enum WorkerMessage : ushort { Request = 1, Started = 2, Completed = 3, Failed = 4, SaveProfile = 5, RedirectedRequest = 6 }
public sealed record LaunchRequest(uint AnsiCodePage, uint OemCodePage, uint LocaleId, uint Charset, uint Flags,
    string ApplicationPath, string CommandLine, string CurrentDirectory, string LocaleName, string TimezoneId);
public sealed record WorkerFrame(WorkerMessage Kind, byte[] Payload);

public static class WorkerProtocol
{
    public const uint Magic = 0x3157454c;
    public const ushort Version = 1;
    public const int MaximumPayloadBytes = 1024 * 1024;
    private static readonly Encoding Utf16 = new UnicodeEncoding(false, false, true);

    public static byte[] EncodeRequest(LaunchRequest request)
    {
        if ((request.Flags & ~31u) != 0) throw new InvalidDataException("Invalid worker launch flags.");
        using var buffer = new MemoryStream();
        using var writer = new BinaryWriter(buffer, Utf16, true);
        writer.Write(request.AnsiCodePage); writer.Write(request.OemCodePage); writer.Write(request.LocaleId);
        writer.Write(request.Charset); writer.Write(request.Flags);
        foreach (var text in new[] { request.ApplicationPath, request.CommandLine, request.CurrentDirectory, request.LocaleName, request.TimezoneId })
        {
            if (text == null || text.IndexOf('\0') >= 0) throw new InvalidDataException("Worker strings cannot contain NUL.");
            var encoded = Utf16.GetBytes(text); writer.Write((uint)encoded.Length); writer.Write(encoded);
        }
        if (buffer.Length > MaximumPayloadBytes) throw new InvalidDataException("Worker request is too large.");
        return buffer.ToArray();
    }

    public static byte[] EncodeRedirectedRequest(LaunchRequest request, ulong input, ulong output, ulong error, uint consoleMask)
    {
        if ((consoleMask & ~7u) != 0) throw new InvalidDataException("Invalid standard-stream console mask.");
        var body = EncodeRequest(request);
        if (body.Length > MaximumPayloadBytes - 28) throw new InvalidDataException("Worker request is too large.");
        var payload = new byte[body.Length + 28];
        BinaryPrimitives.WriteUInt64LittleEndian(payload, input);
        BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(8), output);
        BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(16), error);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(24), consoleMask);
        body.CopyTo(payload, 28);
        return payload;
    }

    public static byte[] EncodeProfileSave(string path, LEProfile profile)
    {
        LEConfig.ValidateProfile(profile);
        using var buffer = new MemoryStream(); using var writer = new BinaryWriter(buffer, Utf16, true);
        var flags = (profile.ShowInMainMenu ? 1u : 0u) | (profile.RunAsAdmin ? 2u : 0u) | (profile.RedirectRegistry ? 4u : 0u)
            | (profile.IsAdvancedRedirection ? 8u : 0u) | (profile.RunWithSuspend ? 16u : 0u) | (profile.RegionPatch ? 32u : 0u);
        writer.Write(flags);
        foreach (var text in new[] { path, profile.Name, profile.Guid, profile.Parameter, profile.Location, profile.Timezone })
        {
            if (text == null || text.IndexOf('\0') >= 0) throw new InvalidDataException("Profile strings cannot contain NUL.");
            var bytes = Utf16.GetBytes(text); writer.Write((uint)bytes.Length); writer.Write(bytes);
        }
        if (buffer.Length > MaximumPayloadBytes) throw new InvalidDataException("Profile save request is too large.");
        return buffer.ToArray();
    }

    public static async Task WriteAsync(Stream pipe, WorkerMessage kind, byte[] payload, CancellationToken token)
    {
        if (payload.Length > MaximumPayloadBytes) throw new InvalidDataException("Worker frame is too large.");
        var header = new byte[12];
        BinaryPrimitives.WriteUInt32LittleEndian(header, Magic);
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(4), Version);
        BinaryPrimitives.WriteUInt16LittleEndian(header.AsSpan(6), (ushort)kind);
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(8), (uint)payload.Length);
        await pipe.WriteAsync(header, token); await pipe.WriteAsync(payload, token); await pipe.FlushAsync(token);
    }

    public static async Task<WorkerFrame> ReadAsync(Stream pipe, CancellationToken token)
    {
        var header = new byte[12]; await pipe.ReadExactlyAsync(header, token);
        var kind = (WorkerMessage)BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(6));
        var length = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(8));
        if (BinaryPrimitives.ReadUInt32LittleEndian(header) != Magic || BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(4)) != Version
            || !Enum.IsDefined(kind) || length > MaximumPayloadBytes) throw new InvalidDataException("Invalid worker frame.");
        var payload = new byte[(int)length]; await pipe.ReadExactlyAsync(payload, token);
        return new(kind, payload);
    }

    public static string ReadFailure(byte[] payload)
    {
        if (payload.Length < 8) throw new InvalidDataException("Invalid worker error.");
        var length = BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(4));
        if ((length & 1) != 0 || length != payload.Length - 8) throw new InvalidDataException("Invalid worker error length.");
        return $"Worker error {BinaryPrimitives.ReadUInt32LittleEndian(payload)}: {Utf16.GetString(payload.AsSpan(8))}";
    }
}
