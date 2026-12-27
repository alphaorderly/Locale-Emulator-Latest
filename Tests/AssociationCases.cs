using System;
using System.Buffers.Binary;
using System.IO;
using LECommonLibrary;
using Microsoft.Win32;

internal static partial class Program
{
    private static void RegisterAssociationCases()
    {
        Case("Association uses declared default verb rather than open", () => CheckAssociationDefaultVerb(includeOpen: true));
        Case("Association resolves default verb when open is absent", () => CheckAssociationDefaultVerb(includeOpen: false));
    }

    private static void CheckAssociationDefaultVerb(bool includeOpen)
    {
        var identifier = Guid.NewGuid().ToString("N");
        var extension = ".leassoc" + identifier;
        var programId = "LocaleEmulator.AssociationFixture." + identifier;
        var executable = FilePath("default play " + identifier + ".exe");
        var otherExecutable = FilePath("other open " + identifier + ".exe");
        WriteAssociationPe(executable);
        WriteAssociationPe(otherExecutable);
        Assert(PEFileReader.GetPEType(executable) == PEType.X32 && PEFileReader.GetPEType(otherExecutable) == PEType.X32);
        using var currentUser = RegistryKey.OpenBaseKey(RegistryHive.CurrentUser, RegistryView.Registry64);
        using var classes = currentUser.OpenSubKey(@"Software\Classes", writable: true)
            ?? throw new Exception("The user Classes key is unavailable.");
        using (var previousExtension = classes.OpenSubKey(extension)) Assert(previousExtension == null, "The extension fixture must be new.");
        using (var previousProgram = classes.OpenSubKey(programId)) Assert(previousProgram == null, "The ProgID fixture must be new.");
        var extensionCreated = false;
        var programCreated = false;
        try
        {
            using (var key = classes.CreateSubKey(extension))
            {
                extensionCreated = true;
                key.SetValue("", programId, RegistryValueKind.String);
            }
            using (var key = classes.CreateSubKey(programId))
            {
                programCreated = true;
                key.SetValue("", "Locale Emulator isolated association fixture", RegistryValueKind.String);
            }
            using (var key = classes.CreateSubKey(programId + @"\shell")) key.SetValue("", "play", RegistryValueKind.String);
            using (var key = classes.CreateSubKey(programId + @"\shell\play\command"))
                key.SetValue("", WindowsArguments.Quote(executable) + " --default \"%1\"", RegistryValueKind.String);
            if (includeOpen)
            {
                using var key = classes.CreateSubKey(programId + @"\shell\open\command");
                key.SetValue("", WindowsArguments.Quote(otherExecutable) + " --open \"%1\"", RegistryValueKind.String);
            }
            // Both queries call the real Windows association API. No executable is run.
            var association = AssociationReader.GetAssociatedProgram(extension);
            Assert(association != null && association[0] == executable && association[1] == "--default \"%1\"",
                "The registered default verb and its arguments were not preserved.");
            Assert(AssociationReader.HaveAssociatedProgram(extension));
        }
        finally
        {
            if (extensionCreated) classes.DeleteSubKeyTree(extension, throwOnMissingSubKey: false);
            if (programCreated) classes.DeleteSubKeyTree(programId, throwOnMissingSubKey: false);
        }
        using (var remainingExtension = classes.OpenSubKey(extension)) Assert(remainingExtension == null, "The isolated extension was not removed.");
        using (var remainingProgram = classes.OpenSubKey(programId)) Assert(remainingProgram == null, "The isolated ProgID was not removed.");
    }

    private static void WriteAssociationPe(string path)
    {
        var bytes = new byte[512];
        BinaryPrimitives.WriteUInt16LittleEndian(bytes, 0x5a4d);
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(0x3c), 64);
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(64), 0x4550);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(68), 0x14c);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(70), 1);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(84), 224);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(86), 2);
        BinaryPrimitives.WriteUInt16LittleEndian(bytes.AsSpan(88), 0x10b);
        BinaryPrimitives.WriteUInt32LittleEndian(bytes.AsSpan(88 + 60), 512);
        File.WriteAllBytes(path, bytes);
    }
}
