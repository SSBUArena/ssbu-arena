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
            // (os-light) OpenSmash Ultimate's hand-off: the setup and the status run without a window and end here (OsSetup.cs)
            var os = OsArgs.Parse(e.Args);
            if (os.Mode == OsMode.Setup || os.Mode == OsMode.Status || (os.Mode == OsMode.PlayRanked && os.Error != null))
            {
                if (os.Mode == OsMode.PlayRanked) { PlayEvent(OsProtocol.Error(OsCode.BadArguments, os.Error)); Shutdown((int)OsCode.BadArguments); return; }
                Shutdown(OsSetup.Run(os));
                return;
            }
            // (os-protocol-v2) the commands without a window: --play, --settings-get, --settings-set, --action, --uninstall
            if (os.Mode == OsMode.Play || os.Mode == OsMode.SettingsGet || os.Mode == OsMode.SettingsSet || os.Mode == OsMode.Action || os.Mode == OsMode.Uninstall)
            {
                Shutdown(RunV2(os));
                return;
            }
            // (os-protocol-v2) --page <page> --opensmash: one page of the window for OpenSmash (MainWindow.OsPage.cs)
            if (e.Args.Contains("--page") && e.Args.Contains("--opensmash") && !OsPageStart(e.Args)) return;
            // (fix/wine-0279, SSBU_ARENA_WINE_CHECK) under Wine: said at once, before any window (WineCheck.cs)
            if (!WineCheck.StartOk(s => Updater.Log(s))) { Shutdown(os.Mode == OsMode.PlayRanked ? (int)OsCode.NotSupported : 0); return; }
            if (os.Mode == OsMode.PlayRanked && !PlayRankedStart(os)) return;
            if (!OnlyLauncher(e.Args))
            {
                if (PlayRanked) PlayEvent(OsProtocol.Event("play", "state", "forwarded", "msg", "SSBU Arena's launcher was already open: it starts Ranked"));
                Shutdown();
                return;
            }
            new UpdateWindow().Show();
        }

        /// <summary>(os-light) --play-ranked: the launcher opens as usual and presses PLAY once it is ready (MainWindow.PlayRanked.cs)</summary>
        public static bool PlayRanked;

        /// <summary>(os-light) a JSON line of --play-ranked on stdout (OpenSmash's launcher reads it when it keeps the pipe)</summary>
        public static void PlayEvent(System.Collections.Generic.Dictionary<string, object> e)
        {
            try { Console.Out.WriteLine(OsProtocol.Json(e)); Console.Out.Flush(); } catch { }
        }

        bool PlayRankedStart(OsArgs os)
        {
            if (Core.Repo == null || !System.IO.File.Exists(Core.Exe))
            {
                PlayEvent(OsProtocol.Error(OsCode.NotInstalled, "SSBU Arena is not installed beside this SSBU-Arena.exe (or its game is not built yet): run --setup-from-opensmash first"));
                Shutdown((int)OsCode.NotInstalled);
                return false;
            }
            PlayRanked = true;
            if (os.TicketStdin) Handoff.FromStdin(TimeSpan.FromSeconds(10));
            Handoff.FromEnvironment();
            Updater.Log("play-ranked: started by another launcher; online pass handed over: " + (Handoff.Active ? Handoff.From : "none (Arena's own sign-in)"));
            PlayEvent(OsProtocol.Event("play", "state", "launcher", "handoff", Handoff.Active ? Handoff.From : "none", "version", Updater.Current.ToString(3)));
            return true;
        }

        /// <summary>(os-protocol-v2) the v2 commands without a window; their errors as v2 lines (OsProtocol.Error2)</summary>
        static int RunV2(OsArgs os)
        {
            OsStd.KeepHere();      // (fix/0281) OpenSmash's pipes stay with this process, never with the game or the setup's children
            // (fix/0281) a ticket in the environment is for --play only (Handoff.FromEnvironment takes it and removes it there): the other
            // commands drop it at once, so install.py, the compilers and Python never inherit it
            if (os.Mode != OsMode.Play) Environment.SetEnvironmentVariable(Handoff.EnvName, null);
            if (os.Error != null)
            {
                var o = new OsOut(null);
                o.Emit(OsProtocol.Error2(OsCode.BadArguments, os.Error));
                return (int)OsCode.BadArguments;
            }
            switch (os.Mode)
            {
                case OsMode.Play: return OsPlay.Run(os);
                case OsMode.SettingsGet: return OsSettings.Get(new OsOut(os.StatusFile));
                case OsMode.SettingsSet:
                    {
                        string input;
                        try { input = OsStd.Input != null ? new System.IO.StreamReader(OsStd.Input, Console.InputEncoding).ReadToEnd() : Console.In.ReadToEnd(); }      // (fix/0281: OsStd's copy)
                        catch { input = null; }
                        return OsSettings.Set(new OsOut(os.StatusFile), input);
                    }
                default: return OsActions.Run(os);
            }
        }

        /// <summary>(os-protocol-v2) --page for OpenSmash: the page's name, held while the window is open (OsLocks.Page); no update check;
        /// the ticket of --ticket-stdin taken as --play takes it</summary>
        public static string OsPage;
        static Mutex osPageLock;

        bool OsPageStart(string[] args)
        {
            int i = Array.IndexOf(args, "--page");
            OsPage = i + 1 < args.Length ? args[i + 1] : "settings";
            if (Core.Repo == null || !System.IO.File.Exists(Core.Exe))
            {
                PlayEvent(OsProtocol.Error2(OsCode.NotInstalled, "SSBU Arena is not installed beside this SSBU-Arena.exe (or its game is not built yet)"));
                Shutdown((int)OsCode.NotInstalled);
                return false;
            }
            // (fix/uninstall-0281) 3 busy, as --play / --action / the setup answer, while another page, a --play, a setup (or an --action
            // that runs it) or the launcher's window is open: the page lock is taken first (a setup that starts now sees it), then the
            // others are looked at. Before, the result of WaitOne was ignored and a page opened during all of them (two install.py on
            // the same build from a repair on the page; two windows writing the settings when they close).
            osPageLock = new Mutex(false, OsLocks.Page);
            bool held;
            try { held = osPageLock.WaitOne(0); } catch (AbandonedMutexException) { held = true; }
            string busy = OsRules.PageBusy(held, OsLocks.Exists(OsLocks.Play), OsLocks.Exists(OsLocks.Setup), OsLocks.Exists(OsLocks.Launcher));
            if (busy != null)
            {
                if (held) try { osPageLock.ReleaseMutex(); } catch { }
                try { osPageLock.Dispose(); } catch { }
                osPageLock = null;
                try { Updater.Log("page (OpenSmash): " + OsPage + " not opened: busy: " + busy); } catch { }
                PlayEvent(OsProtocol.Error2(OsCode.Busy, busy));
                Shutdown((int)OsCode.Busy);
                return false;
            }
            Updater.ForceOff = true;
            OsStd.KeepHere();      // (fix/0281) (a repair from the page runs install.py)
            if (args.Contains("--ticket-stdin")) Handoff.FromStdin(TimeSpan.FromSeconds(3));
            Handoff.FromEnvironment();
            PlayEvent(OsProtocol.Event2("page", "state", "open", "page", OsPage, "handoff", Handoff.Active ? Handoff.From : "none", "version", Updater.Current.ToString(3)));
            return true;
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
            // (os-light) --play-ranked while a launcher is open: that one presses PLAY (its own sign-in; a handed-over pass stays here)
            var play = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\SSBUArena.Launcher.PlayRanked");
            if (!mine)
            {
                // (fix/0281) the mutex is held by a --play or a setup of OpenSmash Ultimate (no window to bring up): this launcher used
                // to close without a word. Now it says why.
                string why = PlayRanked ? null : OsRules.SecondLauncherText(OsLocks.Exists(OsLocks.Play), OsLocks.Exists(OsLocks.Setup));
                if (why != null)
                {
                    try { Updater.Log("launcher not opened: " + why); } catch { }
                    try { MessageBox.Show(why, "SSBU Arena", MessageBoxButton.OK, MessageBoxImage.Information); } catch { }
                    return false;
                }
                AllowSetForegroundWindow(-1);
                if (PlayRanked) play.Set();
                show.Set();
                return false;
            }
            var tp = new Thread(() =>
            {
                while (play.WaitOne())
                    ShowSignal.Forward(Current, app => app.Dispatcher.BeginInvoke(new Action(() =>
                    {
                        var main = Current.Windows.OfType<MainWindow>().FirstOrDefault();
                        if (main != null) main.RequestAutoPlay("another launcher (--play-ranked)");
                        else PlayRanked = true;          // (the update window is still up: MainWindow takes it when it opens)
                    })));
            }) { IsBackground = true };
            tp.Start();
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
