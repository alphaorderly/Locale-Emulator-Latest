using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Threading.Tasks;
using System.Windows;
using LECommonLibrary;

namespace LEGUI;

public partial class AppConfig
{
    private readonly List<CultureInfo> cultures;
    private readonly List<TimeZoneInfo> timezones;
    private readonly string profileGuid;
    private readonly string profileName;
    private readonly bool profileMainMenu;
    private readonly bool readOnly;
    private string TargetPath => App.StandaloneFilePath[..^".le.config".Length];

    public AppConfig()
    {
        InitializeComponent();
        Title += Path.GetFileName(TargetPath);
        cultures = CultureInfo.GetCultures(CultureTypes.AllCultures).OrderBy(c => c.DisplayName).ToList();
        timezones = TimeZoneInfo.GetSystemTimeZones().ToList();
        cbLocation.ItemsSource = cultures.Select(c => c.DisplayName);
        cbTimezone.ItemsSource = timezones.Select(t => t.DisplayName);
        cbLocation.SelectedIndex = cultures.FindIndex(c => c.Name == "ja-JP");
        cbTimezone.SelectedIndex = timezones.FindIndex(t => t.Id == "Tokyo Standard Time");
        var loaded = LEConfig.LoadProfiles(App.StandaloneFilePath);
        readOnly = loaded.Errors.Length != 0;
        if (readOnly)
        {
            MessageBox.Show(string.Join(Environment.NewLine, loaded.Errors) + "\nThe file is read-only in this editor until its errors are repaired.", "Locale Emulator");
            bSaveAppSetting.IsEnabled = bShortcut.IsEnabled = bDeleteAppSetting.IsEnabled = false;
        }
        var profile = loaded.Profiles.FirstOrDefault();
        profileGuid = profile.Guid ?? Guid.NewGuid().ToString();
        profileName = profile.Name ?? Path.GetFileName(TargetPath);
        profileMainMenu = profile.ShowInMainMenu;
        if (loaded.Profiles.Length == 0) return;
        tbAppParameter.Text = profile.Parameter;
        cbLocation.SelectedIndex = cultures.FindIndex(c => c.Name == profile.Location);
        cbTimezone.SelectedIndex = timezones.FindIndex(t => t.Id == profile.Timezone);
        cbStartAsAdmin.IsChecked = profile.RunAsAdmin;
        cbRedirectRegistry.IsChecked = profile.RedirectRegistry;
        cbIsAdvancedRedirection.IsChecked = profile.IsAdvancedRedirection;
        cbStartAsSuspend.IsChecked = profile.RunWithSuspend;
        cbRegionPatch.IsChecked = profile.RegionPatch;
    }

    private async Task<bool> SaveSetting()
    {
        if (readOnly) return false;
        if (cbLocation.SelectedIndex < 0 || cbTimezone.SelectedIndex < 0)
        { MessageBox.Show("Select a valid language and timezone.", "Locale Emulator"); return false; }
        var profile = new LEProfile(profileName, profileGuid, profileMainMenu, tbAppParameter.Text,
            cultures[cbLocation.SelectedIndex].Name, timezones[cbTimezone.SelectedIndex].Id,
            cbStartAsAdmin.IsChecked == true, cbRedirectRegistry.IsChecked == true,
            cbIsAdvancedRedirection.IsChecked == true, cbStartAsSuspend.IsChecked == true,
            cbRegionPatch.IsChecked == true);
        try { LEConfig.SaveApplicationConfigFile(App.StandaloneFilePath, profile); return true; }
        catch (UnauthorizedAccessException)
        {
            if (MessageBox.Show("This application profile needs administrator permission to save. Save with administrator permission?\nYou can also use a global profile.",
                    "Locale Emulator", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return false;
            try { await ProfileSaveBroker.SaveElevatedAsync(App.StandaloneFilePath, profile); return true; }
            catch (Win32Exception e) when (e.NativeErrorCode == 1223) { return false; }
            catch (Exception e) { MessageBox.Show(e.Message, "Locale Emulator"); return false; }
        }
        catch (Exception e) when (e is IOException or ArgumentException)
        { MessageBox.Show(e.Message, "Locale Emulator"); return false; }
    }

    private void CreateShortcut()
    {
        object shell = null;
        try
        {
            shell = new ShellLink(); var link = (IShellLink)shell;
            link.SetPath(AppPaths.Application("LEProc.exe"));
            link.SetArguments(WindowsArguments.Join(["-run", TargetPath]));
            var icon = AssociationReader.GetAssociatedIcon(Path.GetExtension(TargetPath));
            var iconIndex = 0; var iconPath = TargetPath;
            if (!string.IsNullOrEmpty(icon))
            {
                var comma = icon.LastIndexOf(',');
                if (comma > 0 && int.TryParse(icon[(comma + 1)..], out iconIndex)) icon = icon[..comma];
                iconPath = Environment.ExpandEnvironmentVariables(icon.Trim('"').Replace("%1", TargetPath));
            }
            link.SetIconLocation(iconPath, iconIndex);
            link.SetDescription($"Run {Path.GetFileName(TargetPath)} with Locale Emulator");
            link.SetWorkingDirectory(Path.GetDirectoryName(TargetPath));
            var shortcut = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Path.GetFileNameWithoutExtension(TargetPath) + ".lnk");
            if (File.Exists(shortcut) && MessageBox.Show($"Replace the desktop shortcut '{Path.GetFileName(shortcut)}'?", "Locale Emulator", MessageBoxButton.YesNo) != MessageBoxResult.Yes) return;
            ((IPersistFile)link).Save(shortcut, false);
        }
        finally { if (shell != null) Marshal.FinalReleaseComObject(shell); }
    }

    private void RunAndShutdown()
    { using var process = SystemHelper.StartApplication(AppPaths.Application("LEProc.exe"), "-run", TargetPath); Application.Current.Shutdown(); }

    private async void bSaveAppSetting_Click(object sender, RoutedEventArgs e)
    {
        bSaveAppSetting.IsEnabled = bShortcut.IsEnabled = bDeleteAppSetting.IsEnabled = false;
        try { if (await SaveSetting()) RunAndShutdown(); }
        finally { bSaveAppSetting.IsEnabled = bShortcut.IsEnabled = bDeleteAppSetting.IsEnabled = !readOnly; }
    }
    private async void bShortcut_Click(object sender, RoutedEventArgs e)
    {
        bSaveAppSetting.IsEnabled = bShortcut.IsEnabled = bDeleteAppSetting.IsEnabled = false;
        try { if (await SaveSetting()) { CreateShortcut(); RunAndShutdown(); } }
        finally { bSaveAppSetting.IsEnabled = bShortcut.IsEnabled = bDeleteAppSetting.IsEnabled = !readOnly; }
    }
    private void bDeleteAppSetting_Click(object sender, RoutedEventArgs e)
    {
        if (readOnly || MessageBox.Show(I18n.GetString("ConfirmDel"), "Locale Emulator", MessageBoxButton.YesNo) != MessageBoxResult.Yes) return;
        File.Delete(App.StandaloneFilePath);
        Application.Current.Shutdown();
    }
}
