using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.ExceptionServices;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Xml;
using LECommonLibrary;

internal static class GuiSmoke
{
    internal static void Run(string evidenceDirectory)
    {
        Exception failure = null;
        var thread = new Thread(() =>
        {
            try { RunOnSta(Path.GetFullPath(evidenceDirectory)); }
            catch (Exception error) { failure = error is TargetInvocationException { InnerException: { } inner } ? inner : error; }
        }) { IsBackground = true, Name = "Locale Emulator GUI smoke" };
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        if (!thread.Join(TimeSpan.FromSeconds(60))) throw new TimeoutException("The hidden WPF smoke test did not complete within 60 seconds.");
        if (failure != null) ExceptionDispatchInfo.Capture(failure).Throw();
    }

    private static void RunOnSta(string directory)
    {
        Directory.CreateDirectory(directory);
        var formerConfig = LEConfig.GlobalConfigPath;
        var standalone = typeof(LEGUI.App).GetField("StandaloneFilePath", BindingFlags.Static | BindingFlags.NonPublic)
            ?? throw new InvalidOperationException("The standalone profile path field was not found.");
        var formerStandalone = standalone.GetValue(null);
        var formerCulture = CultureInfo.CurrentUICulture;
        Application application = null;
        Window global = null, independent = null;
        try
        {
            // These fixtures never refer to an installed application and no command is invoked.
            var globalPath = Path.Combine(directory, "global-profile.xml");
            var appPath = Path.Combine(directory, "한국어 日本語 game.exe.le.config");
            var profile = new LEProfile("日本語 실행 프로필", "f04b3517-454f-41ba-80fc-b018a73f7e41", true,
                "--file \"C:\\My Files\\한국어.dat\"", "ja-JP", "Tokyo Standard Time", false, true, true, false, true);
            LEConfig.GlobalConfigPath = globalPath;
            LEConfig.SaveGlobalConfigFile(profile);
            LEConfig.SaveApplicationConfigFile(appPath, profile);
            var globalBefore = File.ReadAllBytes(globalPath);
            var appBefore = File.ReadAllBytes(appPath);
            Check(LEConfig.LoadProfiles(globalPath).Errors.Length == 0 && LEConfig.LoadProfiles(appPath).Errors.Length == 0, "GUI fixtures must be valid before creating windows.");
            standalone.SetValue(null, appPath);

            application = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            application.Resources.MergedDictionaries.Add(new ResourceDictionary
            {
                Source = new Uri("pack://application:,,,/LEGUI;component/Lang/DefaultLanguage.xaml", UriKind.Absolute)
            });
            Check(application.Resources["Save"] as string == "Save", "Compiled English resources did not load.");

            var language = Path.Combine(AppPaths.InstallDirectory, "Lang", "ko.xaml");
            Check(File.Exists(language), "The Korean language dictionary must be copied into the test output.");
            CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("ko-KR");
            var i18n = typeof(LEGUI.App).Assembly.GetType("LEGUI.I18n", true);
            var loadLanguage = i18n.GetMethod("LoadLanguage", BindingFlags.Static | BindingFlags.NonPublic)
                ?? throw new InvalidOperationException("The safe language loader was not found.");
            TestLanguageReader(i18n, application.Resources.MergedDictionaries[0], directory);
            loadLanguage.Invoke(null, null);
            Check(application.Resources["Save"] as string == "저장", "The Korean strings were not loaded by the safe language reader.");
            Check(application.Resources["UIFont"] is FontFamily, "The localized font resource was not retained.");

            global = new LEGUI.GlobalConfig();
            independent = new LEGUI.AppConfig();
            Check(!global.IsVisible && !independent.IsVisible, "Smoke-test windows must remain hidden.");
            Check(((ComboBox)global.FindName("cbGlobalProfiles")).SelectedIndex == 0, "The first global profile was not selected.");
            foreach (var window in new[] { global, independent })
            {
                Check(((ComboBox)window.FindName("cbLocation")).SelectedIndex >= 0, "The profile language was not selected.");
                Check(((ComboBox)window.FindName("cbTimezone")).SelectedIndex >= 0, "The profile timezone was not selected.");
                Check(((CheckBox)window.FindName("cbRedirectRegistry")).IsChecked == true, "Registry redirection was not loaded.");
                Check(((CheckBox)window.FindName("cbIsAdvancedRedirection")).IsChecked == true, "Advanced redirection was not loaded.");
                var region = (CheckBox)window.FindName("cbRegionPatch");
                Check(region.IsChecked == true && region.Content as string == "리전 패치 적용", "The region option or its Korean resource was not loaded.");
            }
            Check(((Button)global.FindName("bSaveGlobalSetting")).Content as string == "저장", "The global editor did not apply localized resources.");
            Check(((Button)independent.FindName("bSaveAppSetting")).Content as string == "저장", "The application editor did not apply localized resources.");
            Check((string)typeof(LEGUI.AppConfig).GetField("profileGuid", BindingFlags.Instance | BindingFlags.NonPublic)?.GetValue(independent) == profile.Guid, "The application editor changed the existing GUID.");

            Render(global, "gui-global", directory);
            Render(independent, "gui-app", directory);
            independent.Close(); independent = null;
            global.Close(); global = null;
            CultureInfo.CurrentUICulture = CultureInfo.GetCultureInfo("en-US");
            application.Resources.MergedDictionaries.Clear();
            application.Resources.MergedDictionaries.Add(new ResourceDictionary
            {
                Source = new Uri("pack://application:,,,/LEGUI;component/Lang/DefaultLanguage.xaml", UriKind.Absolute)
            });
            loadLanguage.Invoke(null, null);
            Check(application.Resources["Save"] as string == "Save", "The default English resource fallback did not load.");
            global = new LEGUI.GlobalConfig();
            independent = new LEGUI.AppConfig();
            Check(((Button)global.FindName("bSaveGlobalSetting")).Content as string == "Save"
                && ((Button)independent.FindName("bSaveAppSetting")).Content as string == "Save", "The editors did not apply English resources.");
            Render(global, "gui-global-en", directory);
            Render(independent, "gui-app-en", directory);
            Check(globalBefore.SequenceEqual(File.ReadAllBytes(globalPath)) && appBefore.SequenceEqual(File.ReadAllBytes(appPath)), "Opening or rendering an editor changed its configuration.");
            Check(LEConfig.GetProfiles(globalPath).Single().Guid == profile.Guid && LEConfig.GetProfiles(appPath).Single().Guid == profile.Guid, "A profile GUID changed during the GUI smoke test.");
            File.WriteAllText(Path.Combine(directory, "gui-smoke.txt"),
                "Hidden STA WPF controls created successfully.\nCompiled English and safe Korean resources loaded.\nProfile GUIDs and configuration bytes preserved.\nKorean and English content snapshots rendered on the window background at 96, 144 and 192 DPI.\n");
        }
        finally
        {
            independent?.Close();
            global?.Close();
            application?.Shutdown();
            standalone.SetValue(null, formerStandalone);
            LEConfig.GlobalConfigPath = formerConfig;
            CultureInfo.CurrentUICulture = formerCulture;
        }
    }

    private static void TestLanguageReader(Type i18n, ResourceDictionary originalResources, string directory)
    {
        var read = i18n.GetMethod("ReadLanguage", BindingFlags.Static | BindingFlags.NonPublic)
            ?? throw new InvalidOperationException("The pure language reader was not found.");
        var languagePaths = Directory.GetFiles(Path.Combine(AppPaths.InstallDirectory, "Lang"), "*.xaml");
        Check(languagePaths.Length >= 22, "Every existing language dictionary must be copied for compatibility testing.");
        foreach (var path in languagePaths)
        {
            var resources = (ResourceDictionary)read.Invoke(null, [path, originalResources]);
            Check(resources["Save"] is string && resources["UIFont"] is FontFamily,
                $"The existing language dictionary '{Path.GetFileName(path)}' lost its string or font type.");
        }
        const string start = "<ResourceDictionary xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' xmlns:x='http://schemas.microsoft.com/winfx/2006/xaml' xmlns:system='clr-namespace:System;assembly=mscorlib'>";
        const string finish = "</ResourceDictionary>";
        var fixtures = Path.Combine(directory, "language-fixtures");
        Directory.CreateDirectory(fixtures);
        void Reject(string name, string xml, Type expected)
        {
            var path = Path.Combine(fixtures, name + ".xaml");
            File.WriteAllText(path, xml);
            try { read.Invoke(null, [path, originalResources]); }
            catch (TargetInvocationException error) when (error.InnerException != null && expected.IsInstanceOfType(error.InnerException)) { return; }
            throw new InvalidOperationException($"The language reader accepted '{name}' or raised the wrong exception.");
        }
        Reject("string-font-type", start + "<system:String x:Key='UIFont'>https://invalid.example/font.ttf#Font</system:String>" + finish, typeof(InvalidDataException));
        Reject("font-string-type", start + "<FontFamily x:Key='Save'>Segoe UI</FontFamily>" + finish, typeof(InvalidDataException));
        Reject("font-uri", start + "<FontFamily x:Key='UIFont'>https://invalid.example/font.ttf#Font</FontFamily>" + finish, typeof(InvalidDataException));
        Reject("relative-font-uri", start + "<FontFamily x:Key='UIFont'>font.ttf#Font</FontFamily>" + finish, typeof(InvalidDataException));
        Reject("arbitrary-object", start + "<ObjectDataProvider x:Key='Save'/>" + finish, typeof(InvalidDataException));
        Reject("nested-value", start + "<system:String x:Key='Save'><system:String>Nested</system:String></system:String>" + finish, typeof(InvalidDataException));
        Reject("unknown-key", start + "<system:String x:Key='Unexpected'>Value</system:String>" + finish, typeof(InvalidDataException));
        Reject("duplicate-key", start + "<system:String x:Key='Save'>First</system:String><system:String x:Key='Save'>Second</system:String>" + finish, typeof(InvalidDataException));
        Reject("root-source", start.Replace("<ResourceDictionary ", "<ResourceDictionary Source='https://invalid.example/dictionary.xaml' ") + finish, typeof(InvalidDataException));
        Reject("external-entity", "<!DOCTYPE ResourceDictionary [<!ENTITY remote SYSTEM 'file:///C:/Windows/win.ini'>]>" + start + "<system:String x:Key='Save'>&remote;</system:String>" + finish, typeof(XmlException));
        Reject("oversized", start + "<system:String x:Key='Save'>" + new string('x', 512 * 1024) + "</system:String>" + finish, typeof(InvalidDataException));
        Check(originalResources["Save"] as string == "Save" && originalResources["UIFont"] is FontFamily,
            "A localized dictionary changed the compiled resource catalog during validation.");
        File.WriteAllText(Path.Combine(directory, "language-validation.txt"),
            $"All {languagePaths.Length} existing language dictionaries retain compiled key types.\nString/font type substitution, absolute/relative font URIs, arbitrary objects, nesting, unknown/duplicate keys, root Source, DTD/external entities and oversized files were rejected.\n");
    }

    private static void Render(Window window, string name, string directory)
    {
        var content = window.Content as FrameworkElement ?? throw new InvalidOperationException("The editor has no WPF content.");
        // Content is rendered directly without creating or showing a native window.
        // Reserve the standard non-client frame so the fixture exercises the real client area.
        var frame = SystemParameters.WindowNonClientFrameThickness;
        var width = Math.Max(1, window.Width - frame.Left - frame.Right);
        var height = Math.Max(1, window.Height - frame.Top - frame.Bottom);
        var size = new Size(width, height);
        // A hidden Window has collapsed visibility. Detach its content so the
        // visual can render independently while the host window stays hidden.
        window.Content = null;
        try
        {
            content.Measure(size);
            content.Arrange(new Rect(size));
            content.UpdateLayout();
            Check(content.ActualWidth > 0 && content.ActualHeight > 0, "The hidden editor did not produce a layout.");
            var composed = new DrawingVisual();
            using (var drawing = composed.RenderOpen())
            {
                var rectangle = new Rect(size);
                drawing.DrawRectangle(window.Background ?? Brushes.White, null, rectangle);
                drawing.DrawRectangle(new VisualBrush(content)
                {
                    ViewboxUnits = BrushMappingMode.Absolute, Viewbox = rectangle,
                    ViewportUnits = BrushMappingMode.Absolute, Viewport = rectangle,
                    Stretch = Stretch.Fill
                }, null, rectangle);
            }
            foreach (var dpi in new[] { 96, 144, 192 })
            {
                var bitmap = new RenderTargetBitmap((int)Math.Ceiling(width * dpi / 96.0), (int)Math.Ceiling(height * dpi / 96.0), dpi, dpi, PixelFormats.Pbgra32);
                bitmap.Render(composed);
                var pixels = new byte[checked(bitmap.PixelWidth * bitmap.PixelHeight * 4)];
                bitmap.CopyPixels(pixels, bitmap.PixelWidth * 4, 0);
                Check(pixels.Where((_, index) => index % 4 == 3).Any(alpha => alpha != 0), "The hidden editor snapshot is blank.");
                var firstPixel = BitConverter.ToUInt32(pixels);
                var hasContent = false;
                for (var offset = 4; offset < pixels.Length; offset += 4)
                    if (BitConverter.ToUInt32(pixels, offset) != firstPixel) { hasContent = true; break; }
                Check(hasContent, "The editor snapshot contains only the background.");
                var encoder = new PngBitmapEncoder();
                encoder.Frames.Add(BitmapFrame.Create(bitmap));
                var percent = dpi * 100 / 96;
                using var output = new FileStream(Path.Combine(directory, $"{name}-{percent}.png"), FileMode.Create, FileAccess.Write, FileShare.None);
                encoder.Save(output);
            }
        }
        finally { window.Content = content; }
    }

    private static void Check(bool condition, string message)
    { if (!condition) throw new InvalidOperationException(message); }
}
