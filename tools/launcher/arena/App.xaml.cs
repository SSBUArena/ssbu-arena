// SPDX-License-Identifier: GPL-3.0-or-later
using System;
using System.Globalization;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Data;

namespace Arena
{
    public partial class App : Application
    {
        /// <summary>(0.2.12) the update window first (UpdateWindow.cs); it opens the launcher</summary>
        void OnStartup(object sender, StartupEventArgs e)
        {
            LauncherCrash.Install(this);      // (0.2.73) an error nobody caught: written, sent, shown (LauncherCrash.cs)
            // (fix/install-launcher-errors) "Path" and "PATH" both in the environment (some launchers and shells): one, before any
            // process is started (ProcessStartInfo.EnvironmentVariables threw "Item has already been added" in the setup)
            var merged = ProcessEnv.MergeDuplicates();
            if (merged.Count > 0) try { Updater.Log("environment: " + string.Join(", ", merged) + " merged into one"); } catch { }
            // (fix/wine-0279, SSBU_ARENA_WINE_CHECK) under Wine: said at once, before any window (WineCheck.cs)
            if (!WineCheck.StartOk(s => Updater.Log(s))) { Shutdown(); return; }
            if (!OnlyLauncher(e.Args)) { Shutdown(); return; }
            new UpdateWindow().Show();
        }

        static Mutex only;              // kept for the whole life of the process

        /// <summary>(0.2.26) one launcher at a time: a second one brings the first to the screen (it may be in the notification area) and
        /// ends. The new launcher of a self-update waits for the old one. A launcher opened on a replay or a page is a tool's: it just runs.</summary>
        static bool OnlyLauncher(string[] args)
        {
            if (args.Contains("--replay") || args.Contains("--page")) return true;
            only = new Mutex(false, @"Local\SSBUArena.Launcher");
            bool mine;
            try { mine = only.WaitOne(args.Contains("--updated") || args.Contains("--moved") ? 20000 : 0); }      // (--moved: MainWindow.Setup.cs MoveAndInstall)
            catch (AbandonedMutexException) { mine = true; }
            var show = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\SSBUArena.Launcher.Show");
            if (!mine)
            {
                AllowSetForegroundWindow(-1);
                show.Set();
                return false;
            }
            var t = new Thread(() =>
            {
                while (show.WaitOne())
                    ShowSignal.Forward(Current, app => app.Dispatcher.BeginInvoke(new Action(() =>      // (ShowSignal.cs: no application, nothing to show)
                    {
                        var main = Current.Windows.OfType<MainWindow>().FirstOrDefault();
                        if (main != null) main.FromTray();
                        else if (Current.MainWindow != null) Current.MainWindow.Activate();
                    })));
            }) { IsBackground = true };
            t.Start();
            return true;
        }

        [System.Runtime.InteropServices.DllImport("user32.dll")]
        static extern bool AllowSetForegroundWindow(int processId);
    }

    /// <summary>a length times the converter parameter (the hero art: a share of the card's width)</summary>
    public sealed class Scale : IValueConverter
    {
        public static readonly Scale Instance = new Scale();
        public object Convert(object v, Type t, object p, CultureInfo c)
        {
            return (v is double d ? d : 0) * double.Parse((string)p, CultureInfo.InvariantCulture);
        }
        public object ConvertBack(object v, Type t, object p, CultureInfo c) { throw new NotSupportedException(); }
    }
}
