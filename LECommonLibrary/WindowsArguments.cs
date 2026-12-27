using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;

namespace LECommonLibrary;

public static class WindowsArguments
{
    public static string Quote(string value)
    {
        ArgumentNullException.ThrowIfNull(value);
        if (value.IndexOf('\0') >= 0) throw new ArgumentException("Windows arguments cannot contain NUL.", nameof(value));
        if (value.Length > 0 && !value.Any(c => char.IsWhiteSpace(c) || c == '"')) return value;
        var result = new StringBuilder("\"");
        var slashes = 0;
        foreach (var c in value)
        {
            if (c == '\\') { slashes++; continue; }
            if (c == '"') result.Append('\\', slashes * 2 + 1);
            else result.Append('\\', slashes);
            result.Append(c);
            slashes = 0;
        }
        result.Append('\\', slashes * 2).Append('"');
        return result.ToString();
    }

    public static string Join(IEnumerable<string> arguments) => string.Join(" ", arguments.Select(Quote));
    public static string ForApplication(string path, string configuredParameters, IEnumerable<string> arguments) =>
        Quote(path) + " " + (string.IsNullOrEmpty(configuredParameters) ? Join(arguments) : configuredParameters);

    public static string ExpandFileTemplate(string template, string path, string parameters)
    {
        var result = new StringBuilder();
        var quotedPath = "\"" + path + "\"";
        for (var i = 0; i < template.Length; i++)
        {
            if (template[i] == '"' && i + 3 < template.Length && template[i + 1] == '%'
                && (template[i + 2] == '1' || char.ToUpperInvariant(template[i + 2]) == 'L') && template[i + 3] == '"')
            { result.Append(quotedPath); i += 3; }
            else if (template[i] == '%' && i + 1 < template.Length && (template[i + 1] == '1' || char.ToUpperInvariant(template[i + 1]) == 'L'))
            { result.Append(quotedPath); i++; }
            else if (template[i] == '%' && i + 1 < template.Length && template[i + 1] == '*')
            { result.Append(parameters); i++; }
            else result.Append(template[i]);
        }
        return result.ToString();
    }
}
