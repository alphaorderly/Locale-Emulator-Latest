using System;
using System.Globalization;
using System.Windows;
using LECommonLibrary;

namespace LEGUI;

public partial class App : Application
{
    internal static string StandaloneFilePath = string.Empty;

    private void App_OnStartup(object sender, StartupEventArgs e)
    {
        DispatcherUnhandledException += (_, error) =>
        { MessageBox.Show(error.Exception.Message, "Locale Emulator", MessageBoxButton.OK, MessageBoxImage.Error); error.Handled = true; };
        try
        {
            if (e.Args.Length != 0)
            {
                StandaloneFilePath = SystemHelper.EnsureAbsolutePath(e.Args[0]);
                if (!StandaloneFilePath.EndsWith(".le.config", StringComparison.OrdinalIgnoreCase)) StandaloneFilePath += ".le.config";
            }
            LEConfig.CheckGlobalConfigFile(true);
            I18n.LoadLanguage();
            MainWindow = StandaloneFilePath.Length == 0 ? new GlobalConfig() : new AppConfig();
            MainWindow.Show();
        }
        catch (Exception error)
        { MessageBox.Show(error.Message, "Locale Emulator", MessageBoxButton.OK, MessageBoxImage.Error); Shutdown(1); }
    }
}
