using System;
using System.Diagnostics;
using System.Drawing;
using System.Windows.Forms;
using LECommonLibrary;

namespace LEUpdater;

internal sealed class ApplicationUpdater : ApplicationContext
{
    private readonly NotifyIcon icon = new() { Icon = Icon.ExtractAssociatedIcon(Environment.ProcessPath) ?? SystemIcons.Application };
    private readonly System.Windows.Forms.Timer lifetime = new() { Interval = 30000 };
    private readonly bool scheduled;
    public ApplicationUpdater(bool scheduled)
    {
        this.scheduled = scheduled;
        Application.Idle += Start;
        lifetime.Tick += (_, _) => ExitThread();
        icon.BalloonTipClosed += (_, _) => ExitThread();
        icon.DoubleClick += (_, _) => ExitThread();
    }

    private async void Start(object sender, EventArgs args)
    {
        Application.Idle -= Start;
        try
        {
            var update = await new UpdateService().CheckAsync(new Version(GlobalHelper.GetLEVersion()), scheduled);
            if (update == null) { ExitThread(); return; }
            icon.BalloonTipClicked += (_, _) =>
            {
                try { Process.Start(new ProcessStartInfo(update.ReleasePage.AbsoluteUri) { UseShellExecute = true }); }
                catch (Exception error) { MessageBox.Show(error.Message, "Locale Emulator"); }
                ExitThread();
            };
            icon.Visible = true;
            icon.Text = "Locale Emulator update available";
            icon.ShowBalloonTip(10000, $"Locale Emulator {update.Version} available", "Click to open the release download page.", ToolTipIcon.Info);
            lifetime.Start();
        }
        catch (Exception error)
        {
            if (!scheduled) MessageBox.Show(error.Message, "Locale Emulator Update", MessageBoxButtons.OK, MessageBoxIcon.Error);
            else Trace.WriteLine(error.Message);
            ExitThread();
        }
    }
    protected override void Dispose(bool disposing)
    {
        if (disposing) { Application.Idle -= Start; lifetime.Dispose(); icon.Visible = false; icon.Dispose(); }
        base.Dispose(disposing);
    }
}
