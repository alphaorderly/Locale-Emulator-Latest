using System;
using System.Collections;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Media;
using System.Xml;
using System.Xml.Linq;
using LECommonLibrary;

namespace LEGUI;

internal static class I18n
{
    private static ResourceDictionary dictionary;
    internal static string GetString(string key) => dictionary?[key] as string ?? key;

    internal static void LoadLanguage()
    {
        var resources = new ResourceDictionary();
        foreach (var original in Application.Current.Resources.MergedDictionaries)
            foreach (DictionaryEntry entry in original) resources[entry.Key] = entry.Value;
        var culture = CultureInfo.CurrentUICulture;
        var language = culture.TwoLetterISOLanguageName == "id" ? "ind" : culture.TwoLetterISOLanguageName;
        var candidates = new[] { culture.Name, language }.Select(name => Path.Combine(AppPaths.InstallDirectory, "Lang", name + ".xaml"));
        var path = candidates.FirstOrDefault(File.Exists);
        if (path != null)
        {
            try
            {
                var localized = ReadLanguage(path, resources);
                foreach (DictionaryEntry entry in localized) resources[entry.Key] = entry.Value;
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException or XmlException or InvalidDataException or ArgumentException)
            { MessageBox.Show($"The language file could not be loaded. English will be used.\n{error.Message}", "Locale Emulator"); }
        }
        dictionary = resources;
        Application.Current.Resources.MergedDictionaries.Clear();
        Application.Current.Resources.MergedDictionaries.Add(resources);
    }

    private static ResourceDictionary ReadLanguage(string path, ResourceDictionary originalResources)
    {
        ArgumentNullException.ThrowIfNull(originalResources);
        using var input = File.OpenRead(path);
        if (input.Length > 512 * 1024) throw new InvalidDataException("Language file is too large.");
        using var reader = XmlReader.Create(input, new XmlReaderSettings
        { DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null, MaxCharactersInDocument = 512 * 1024 });
        var document = XDocument.Load(reader);
        XNamespace wpf = "http://schemas.microsoft.com/winfx/2006/xaml/presentation";
        XNamespace system = "clr-namespace:System;assembly=mscorlib";
        XNamespace x = "http://schemas.microsoft.com/winfx/2006/xaml";
        if (document.Root?.Name != wpf + "ResourceDictionary"
            || document.Root.Attributes().Any(attribute => !attribute.IsNamespaceDeclaration))
            throw new InvalidDataException("Invalid language dictionary.");
        var localized = new ResourceDictionary();
        foreach (var element in document.Root.Elements())
        {
            var key = element.Attribute(x + "Key")?.Value;
            if (key == null || !originalResources.Contains(key) || localized.Contains(key) || element.HasElements
                || element.Attributes().Any(attribute => !attribute.IsNamespaceDeclaration && attribute.Name != x + "Key"))
                throw new InvalidDataException("Only known, unique and simple keyed language values are allowed.");
            // Match the compiled resource type before assigning any value. In particular,
            // a String named UIFont must never reach WPF's implicit FontFamily conversion.
            var original = originalResources[key];
            if (element.Name == system + "String" && original is string)
                localized[key] = element.Value;
            else if (element.Name == wpf + "FontFamily" && original is FontFamily)
            {
                var name = element.Value;
                if (string.IsNullOrWhiteSpace(name) || name.IndexOfAny([':', '/', '\\', '#', '\0']) >= 0)
                    throw new InvalidDataException("A font resource must contain a local font family name.");
                localized[key] = new FontFamily(name);
            }
            else throw new InvalidDataException($"Language resource '{key}' does not match its compiled string or font type.");
        }
        return localized;
    }
}
