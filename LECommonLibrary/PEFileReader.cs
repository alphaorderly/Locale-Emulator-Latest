using System.IO;
using System.Reflection.PortableExecutable;

namespace LECommonLibrary;

public enum PEType { X32, X64, Unknown }
public static class PEFileReader
{
    public static PEType GetPEType(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return PEType.Unknown;
        try
        {
            using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var reader = new PEReader(file);
            var header = reader.PEHeaders;
            if (header.PEHeader == null) return PEType.Unknown;
            if (header.CoffHeader.Machine == Machine.Amd64) return PEType.X64;
            if (header.CoffHeader.Machine != Machine.I386) return PEType.Unknown;
            if (header.CorHeader != null && (header.CorHeader.Flags & CorFlags.ILOnly) != 0
                && (header.CorHeader.Flags & (CorFlags.Requires32Bit | CorFlags.Prefers32Bit)) == 0) return PEType.Unknown;
            return PEType.X32;
        }
        catch (System.Exception error) when (error is IOException or System.UnauthorizedAccessException or System.BadImageFormatException)
        { return PEType.Unknown; }
    }
}
