using System;
using System.Drawing;
using System.Windows.Forms;

namespace LEUpdater;

internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        Application.SetHighDpiMode(HighDpiMode.PerMonitorV2);
        Application.EnableVisualStyles();
        using var context = new ApplicationUpdater(args.Length != 0);
        Application.Run(context);
    }
}
