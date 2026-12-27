using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Effects;
using LECommonLibrary;

namespace LEGUI;

public partial class GlobalConfig
{
    private readonly List<CultureInfo> cultures;
    private readonly List<TimeZoneInfo> timezones;
    private List<LEProfile> profiles;
    private readonly bool readOnly;

    public GlobalConfig()
    {
        InitializeComponent();
        cultures = CultureInfo.GetCultures(CultureTypes.AllCultures).OrderBy(c => c.DisplayName).ToList();
        timezones = TimeZoneInfo.GetSystemTimeZones().ToList();
        cbLocation.ItemsSource = cultures.Select(c => c.DisplayName);
        cbTimezone.ItemsSource = timezones.Select(t => t.DisplayName);
        cbLocation.SelectedIndex = cultures.FindIndex(c => c.Name == "ja-JP");
        cbTimezone.SelectedIndex = timezones.FindIndex(t => t.Id == "Tokyo Standard Time");
        var loaded = LEConfig.LoadProfiles(LEConfig.GlobalConfigPath);
        profiles = loaded.Profiles.ToList(); readOnly = loaded.Errors.Length != 0;
        if (readOnly) MessageBox.Show(string.Join(Environment.NewLine, loaded.Errors) + "\nThe file is read-only in this editor until its errors are repaired.", "Locale Emulator");
        cbGlobalProfiles.ItemsSource = profiles.Select(p => p.Name).ToArray();
        cbGlobalProfiles.SelectedIndex = profiles.Count == 0 ? -1 : 0;
        bSaveGlobalSettingAs.IsEnabled = !readOnly;
        UpdateButtons();
    }

    private void UpdateButtons()
    { bDeleteGlobalSetting.IsEnabled = bSaveGlobalSetting.IsEnabled = !readOnly && cbGlobalProfiles.SelectedIndex >= 0; }

    private LEProfile ReadSelection(LEProfile profile)
    {
        if (cbLocation.SelectedIndex < 0 || cbTimezone.SelectedIndex < 0) throw new ArgumentException("Select a valid language and timezone.");
        profile.Location = cultures[cbLocation.SelectedIndex].Name; profile.Timezone = timezones[cbTimezone.SelectedIndex].Id;
        profile.ShowInMainMenu = cbShowInMainMenu.IsChecked == true; profile.RunAsAdmin = cbStartAsAdmin.IsChecked == true;
        profile.RedirectRegistry = cbRedirectRegistry.IsChecked == true; profile.IsAdvancedRedirection = cbIsAdvancedRedirection.IsChecked == true;
        profile.RunWithSuspend = cbStartAsSuspend.IsChecked == true;
        profile.RegionPatch = cbRegionPatch.IsChecked == true; return profile;
    }

    private void Commit(List<LEProfile> changed, int selection)
    {
        LEConfig.SaveGlobalConfigFile(changed.ToArray()); // Update the UI only after the atomic save succeeds.
        profiles = changed; cbGlobalProfiles.ItemsSource = profiles.Select(p => p.Name).ToArray();
        cbGlobalProfiles.SelectedIndex = profiles.Count == 0 ? -1 : Math.Clamp(selection, 0, profiles.Count - 1);
        UpdateButtons();
    }

    private void bSaveGlobalSetting_Click(object sender, RoutedEventArgs e)
    {
        if (readOnly || cbGlobalProfiles.SelectedIndex < 0) return;
        var index = cbGlobalProfiles.SelectedIndex; var changed = profiles.ToList(); changed[index] = ReadSelection(changed[index]); Commit(changed, index);
    }

    private void cbGlobalProfiles_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        UpdateButtons();
        if (cbGlobalProfiles.SelectedIndex < 0 || profiles == null) return;
        var profile = profiles[cbGlobalProfiles.SelectedIndex];
        cbLocation.SelectedIndex = cultures.FindIndex(c => c.Name == profile.Location);
        cbTimezone.SelectedIndex = timezones.FindIndex(t => t.Id == profile.Timezone);
        cbShowInMainMenu.IsChecked = profile.ShowInMainMenu; cbStartAsAdmin.IsChecked = profile.RunAsAdmin;
        cbRedirectRegistry.IsChecked = profile.RedirectRegistry; cbIsAdvancedRedirection.IsChecked = profile.IsAdvancedRedirection;
        cbStartAsSuspend.IsChecked = profile.RunWithSuspend;
        cbRegionPatch.IsChecked = profile.RegionPatch;
    }

    private void bSaveGlobalSettingAs_Click(object sender, RoutedEventArgs e)
    {
        if (readOnly) return;
        mainGrid.Effect = new BlurEffect();
        try
        {
            var input = new InputBox { Owner = this, WindowStartupLocation = WindowStartupLocation.CenterOwner,
                Instruction = I18n.GetString("SaveAsInstruction"), OkText = I18n.GetString("Save"), CancelText = I18n.GetString("Cancel") };
            if (input.ShowDialog() != true || string.IsNullOrWhiteSpace(input.Text)) return;
            var profile = ReadSelection(new LEProfile(true)); profile.Name = input.Text;
            var changed = profiles.ToList(); changed.Add(profile); Commit(changed, changed.Count - 1);
        }
        finally { mainGrid.Effect = null; }
    }

    private void bDeleteGlobalSetting_Click(object sender, RoutedEventArgs e)
    {
        if (readOnly || cbGlobalProfiles.SelectedIndex < 0 || MessageBox.Show(I18n.GetString("ConfirmDel"), "Locale Emulator", MessageBoxButton.YesNo) != MessageBoxResult.Yes) return;
        var index = cbGlobalProfiles.SelectedIndex; var changed = profiles.ToList(); changed.RemoveAt(index); Commit(changed, index);
    }
}
