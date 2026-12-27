using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Xml;
using System.Xml.Linq;
using Microsoft.Win32;

namespace LECommonLibrary;

public sealed record ProfileLoadResult(LEProfile[] Profiles, string[] Errors, bool Missing)
{
    public void ThrowIfInvalid()
    {
        if (Errors.Length != 0) throw new InvalidDataException(string.Join(Environment.NewLine, Errors));
    }
}

public static class LEConfig
{
    public static string GlobalConfigPath = AppPaths.GlobalConfig;
    public const long MaximumConfigBytes = 1024 * 1024;

    public static ProfileLoadResult LoadProfiles(string path)
    {
        if (!File.Exists(path)) return new([], [], true);
        var profiles = new List<LEProfile>();
        var errors = new List<string>();
        try
        {
            using var input = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (input.Length > MaximumConfigBytes) throw new InvalidDataException("Profile file exceeds 1 MiB.");
            using var reader = XmlReader.Create(input, new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null, MaxCharactersInDocument = MaximumConfigBytes });
            var document = XDocument.Load(reader);
            if (document.Root?.Name != "LEConfig" || document.Root.Element("Profiles") == null)
                throw new InvalidDataException("Expected LEConfig/Profiles.");
            foreach (var node in document.Root.Element("Profiles").Elements("Profile"))
            {
                try
                {
                    string Required(string name, bool attribute = false) =>
                        (attribute ? node.Attribute(name)?.Value : node.Element(name)?.Value) ?? throw new InvalidDataException($"Missing {name}.");
                    bool OptionalFlag(string name, bool fallback) => node.Element(name) is { } value ? bool.Parse(value.Value) : fallback;
                    var profile = new LEProfile(Required("Name", true), Required("Guid", true), bool.Parse(Required("MainMenu", true)),
                        Required("Parameter"), Required("Location"), Required("Timezone"), OptionalFlag("RunAsAdmin", false),
                        OptionalFlag("RedirectRegistry", true), OptionalFlag("IsAdvancedRedirection", false), OptionalFlag("RunWithSuspend", false),
                        OptionalFlag("RegionPatch", false));
                    ValidateProfile(profile);
                    if (profiles.Any(p => Guid.Parse(p.Guid) == Guid.Parse(profile.Guid))) throw new InvalidDataException("Duplicate profile GUID.");
                    profiles.Add(profile);
                }
                catch (Exception e) when (e is FormatException or ArgumentException or InvalidDataException or TimeZoneNotFoundException or InvalidTimeZoneException)
                { errors.Add($"{path}: profile '{node.Attribute("Name")?.Value}': {e.Message}"); }
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or XmlException or InvalidDataException)
        { errors.Add($"{path}: {e.Message}"); }
        return new(profiles.ToArray(), errors.ToArray(), false);
    }

    public static void ValidateProfile(LEProfile profile)
    {
        if (string.IsNullOrWhiteSpace(profile.Name) || !Guid.TryParse(profile.Guid, out _)) throw new InvalidDataException("A profile needs a name and valid GUID.");
        if (profile.Name.IndexOf('\0') >= 0) throw new InvalidDataException("Invalid profile name.");
        if (profile.Parameter == null || profile.Parameter.IndexOf('\0') >= 0) throw new InvalidDataException("Invalid parameters.");
        CultureInfo.GetCultureInfo(profile.Location ?? throw new InvalidDataException("Missing language."));
        TimeZoneInfo.FindSystemTimeZoneById(profile.Timezone ?? throw new InvalidDataException("Missing timezone."));
    }

    public static LEProfile[] GetProfiles() => GetProfiles(GlobalConfigPath);
    public static LEProfile[] GetProfiles(string path) { var result = LoadProfiles(path); result.ThrowIfInvalid(); return result.Profiles; }
    public static LEProfile GetProfile(string name) => GetProfiles().First(p => p.Name == name);

    public static bool CheckGlobalConfigFile(bool buildNewConfig)
    {
        if (buildNewConfig && !File.Exists(GlobalConfigPath))
        {
            if (SystemHelper.IsAdministrator() && string.Equals(GlobalConfigPath, AppPaths.GlobalConfig, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("Start Locale Emulator normally once to import your user profiles before running it as administrator.");
            InitializeGlobalConfig(LegacyCandidates());
        }
        return File.Exists(GlobalConfigPath);
    }

    public static void InitializeGlobalConfig(IEnumerable<string> candidates)
    {
        if (File.Exists(GlobalConfigPath)) return;
        foreach (var candidate in candidates.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            if (!File.Exists(candidate) || Path.GetFullPath(candidate).Equals(Path.GetFullPath(GlobalConfigPath), StringComparison.OrdinalIgnoreCase)) continue;
            var loaded = LoadProfiles(candidate); loaded.ThrowIfInvalid();
            WriteConfig(GlobalConfigPath, loaded.Profiles, true);
            return;
        }
        WriteConfig(GlobalConfigPath, [
            new LEProfile("Run in Japanese", Guid.NewGuid().ToString(), false, "", "ja-JP", "Tokyo Standard Time", false, true, false, false),
            new LEProfile("Run in Japanese (Admin)", Guid.NewGuid().ToString(), false, "", "ja-JP", "Tokyo Standard Time", true, true, false, false)], true);
    }

    private static IEnumerable<string> LegacyCandidates()
    {
        yield return AppPaths.Application("LEConfig.xml");
        foreach (var hive in new[] { RegistryHive.CurrentUser, RegistryHive.LocalMachine })
        {
            using var root = RegistryKey.OpenBaseKey(hive, RegistryView.Registry64);
            using var key = root.OpenSubKey(@"Software\Locale Emulator");
            if (key?.GetValue("LegacyInstallDirectory") is string path)
            {
                if (Uri.TryCreate(path, UriKind.Absolute, out var uri) && uri.IsFile) path = uri.LocalPath;
                if (Path.IsPathFullyQualified(path)) yield return Path.Combine(path, "LEConfig.xml");
            }
        }
    }

    public static void SaveGlobalConfigFile(params LEProfile[] profiles) => WriteConfig(GlobalConfigPath, profiles);
    public static void SaveApplicationConfigFile(string path, LEProfile profile) => WriteConfig(path, [profile]);

    private static void WriteConfig(string path, LEProfile[] profiles, bool createOnly = false)
    {
        foreach (var profile in profiles) ValidateProfile(profile);
        if (profiles.Select(p => Guid.Parse(p.Guid)).Distinct().Count() != profiles.Length) throw new InvalidDataException("Duplicate profile GUID.");
        path = Path.GetFullPath(path);
        Directory.CreateDirectory(Path.GetDirectoryName(path));
        using var writeLock = new FileStream(path + ".lock", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None, 1, FileOptions.DeleteOnClose);
        if (createOnly && File.Exists(path)) return;
        if (File.Exists(path)) LoadProfiles(path).ThrowIfInvalid();
        var tree = new XElement("LEConfig", new XElement("Profiles", profiles.Select(p => new XElement("Profile",
            new XAttribute("Name", p.Name), new XAttribute("Guid", p.Guid), new XAttribute("MainMenu", p.ShowInMainMenu),
            new XElement("Parameter", p.Parameter), new XElement("Location", p.Location), new XElement("Timezone", p.Timezone),
            new XElement("RunAsAdmin", p.RunAsAdmin), new XElement("RedirectRegistry", p.RedirectRegistry),
            new XElement("IsAdvancedRedirection", p.IsAdvancedRedirection), new XElement("RunWithSuspend", p.RunWithSuspend),
            new XElement("RegionPatch", p.RegionPatch)))));
        var temporary = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None, 4096, FileOptions.WriteThrough))
            {
                using (var writer = XmlWriter.Create(stream, new XmlWriterSettings { Encoding = new UTF8Encoding(false), Indent = true, CloseOutput = false, NewLineHandling = NewLineHandling.Entitize })) tree.Save(writer);
                stream.Flush(true);
            }
            if (new FileInfo(temporary).Length > MaximumConfigBytes) throw new InvalidDataException("Profile file exceeds 1 MiB.");
            if (File.Exists(path)) File.Replace(temporary, path, path + ".bak");
            else File.Move(temporary, path);
        }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }
}
