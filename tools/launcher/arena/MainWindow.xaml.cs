// SPDX-License-Identifier: GPL-3.0-or-later
// SSBU Arena launcher window: home (play, player, setup), replays, community, settings. The work is in Core.cs.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;

namespace Arena
{
    public partial class MainWindow : Window
    {
        List<Check> checks;                 // last game files check (null while it runs)
        bool shadersOk = true;              // the shaders prepared for this exe and graphics driver (last check)
        List<string> missingCodecs = new List<string>();
        List<Pad> pads = new List<Pad>();   // the game's own list (--pad-list)
        List<string> padGuids = new List<string>();
        int xinput;
        Process game;
        bool loading = true;                // filling the fields: their change events must not save

        public MainWindow()
        {
            InitializeComponent();
            SendLogsSwitch();      // (0.2.73) SSBU_ARENA_SEND_LOGS=0 hides the Send logs buttons (MainWindow.Logs.cs)
            VersionText.Text = "v" + Updater.Current.ToString(3); HomeNewsVersion.Text = Updater.Current.ToString(3);      // (0.2.11) the release in use, in the status bar after the online state
            // (0.2.18) opens at the design size (DesignW x DesignH under the title bar: the page is not scaled, its text is sharp) when
            // the screen has room, else at 88 % of the work area in the same shape
            {   var wa = SystemParameters.WorkArea; double dw = DesignW, dh = DesignH + 36, k = Math.Min(1.0, Math.Min(wa.Width * 0.88 / dw, wa.Height * 0.88 / dh));
                // (hotfix setup-scroll) with a big Windows scaling the screen can be smaller than 960 x 600: the smallest size is then the screen's
                MinWidth = Math.Min(MinWidth, Math.Floor(wa.Width)); MinHeight = Math.Min(MinHeight, Math.Floor(wa.Height));
                Width = Math.Max(MinWidth, Math.Round(dw * k)); Height = Math.Max(MinHeight, Math.Round(dh * k)); }
            // (0.2.8) resizing keeps the window's proportions (the page is laid out for one shape)
            SourceInitialized += (s0, e0) => { FitMinSize(); System.Windows.Interop.HwndSource.FromHwnd(new System.Windows.Interop.WindowInteropHelper(this).Handle).AddHook(KeepAspect); };
            DpiChanged += (s0, e0) => FitMinSize();      // another monitor, another scaling
            Core.Load();
            InitLeaderboard();
            InitOpenSmash();
            InitBench();      // (0.2.58) Settings > Benchmark (MainWindow.Bench.cs)
            SpaceOut(this);
            ControlsInit();      // (0.2.78) Settings > Controls (MainWindow.Controls.cs): before FillSettings, the pad buttons moved into it
            FillSettings();
            loading = false;
            RefreshPlayer();
            RefreshOnline();
            SetPadState();
            // (hotfix setup-scroll) maximized = the monitor's work area exactly (WM_GETMINMAXINFO in KeepAspect), no frame past the screen: no margin
            Closing += (s, e) =>
            {
                // (online-mm 15/11) while an online game runs the X leaves the launcher in the notification area whatever the setting:
                // the launcher renews the game's online pass (13/11 22:07: a player's launcher stopped while the game was in a room,
                // the lobby dropped the game 35 minutes later). SSBU_ARENA_PASS_GUARD=0: as before
                bool keepForPass = PassGuard && game != null && Core.Ticket != null;
                if ((Core.CloseToTray || keepForPass) && !quitting && App.OsPage == null)      // (os-protocol-v2: a page for OpenSmash closes) (0.2.26) Settings > Launcher: the X leaves it in the notification area
                {
                    e.Cancel = true;
                    SaveQuiet();
                    ToTray();
                    if (!trayToldOnce) { trayToldOnce = true; tray.ShowBalloonTip(4000, "SSBU Arena is still open", keepForPass && !Core.CloseToTray
                        ? "It keeps your online pass while the game is online. Open it or quit it from this icon." : "Open it or quit it from this icon.", System.Windows.Forms.ToolTipIcon.None); }
                    return;
                }
                SaveQuiet();
                PadLiveStop();
                if (prep != null) { prepCancelled = true; try { prep.Kill(); } catch { } }
                if (makingSave) { quitting = true; Core.StopMakeSave(); }      // (make-save) the hidden game ends with the launcher (KillOnExit covers a launcher killed)
                if (setupProc != null) SetupStop_Click(null, null);      // install.py is resumable
            };
            var poll = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
            poll.Tick += (s, e) => { int n = Core.XInputCount(); if (n != xinput) { xinput = n; SetPadState(); } };
            poll.Start();
            xinput = Core.XInputCount();
            if (Environment.GetEnvironmentVariable("SSBU_ARENA_CRASH_TEST") == "1")      // (test) the newest crash file sent as after a game
                Task.Run(() => { for (int w = 0; w < 60 && !Account.SignedIn; w++) System.Threading.Thread.Sleep(500); bool sent = CrashReport.SendIfCrashed(DateTime.MinValue, out bool crashed); Updater.Log("crash test: crashed " + crashed + ", sent " + sent); });
            Loaded += (s, e) => { StartOnlineCount(); MeasureRegions(); RunChecks(); SharedAtStart(); FindPads(); OpenFromArgs(); OsPageApply(); OpenReplayFromArgs(); ResumeAccount(); CheckUpdates(); if (App.PlayRanked) RequestAutoPlay("--play-ranked"); Task.Run(() => Core.MakeLoadingArt()); Task.Run(() => Core.MakeAvatars()).ContinueWith(t => FillAvatars(), TaskScheduler.FromCurrentSynchronizationContext()); };
            Scaled.SizeChanged += (s, e) => Rescale();
            SizeChanged += (s, e) => Rescale();
        }

        [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
        struct Rect32 { public int Left, Top, Right, Bottom; }

        [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
        struct MinMaxInfo { public int ResX, ResY, MaxSizeX, MaxSizeY, MaxPosX, MaxPosY, MinTrackX, MinTrackY, MaxTrackX, MaxTrackY; }

        [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
        struct MonitorInfo { public int Size; public Rect32 Monitor, Work; public uint Flags; }

        [System.Runtime.InteropServices.DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
        [System.Runtime.InteropServices.DllImport("user32.dll")] static extern bool GetMonitorInfo(IntPtr monitor, ref MonitorInfo info);

        const double ShapeW = 960, ShapeH = 600;      // the window's shape (the XAML's MinWidth x MinHeight)

        /// <summary>(hotfix setup-scroll) the work area of the window's monitor, in pixels; false when it cannot be read</summary>
        static bool WorkArea(IntPtr hwnd, out Rect32 work, out Rect32 monitor)
        {
            var mi = new MonitorInfo { Size = System.Runtime.InteropServices.Marshal.SizeOf(typeof(MonitorInfo)) };
            bool ok = GetMonitorInfo(MonitorFromWindow(hwnd, 2), ref mi);      // MONITOR_DEFAULTTONEAREST
            work = mi.Work; monitor = mi.Monitor;
            return ok && work.Right > work.Left && work.Bottom > work.Top;
        }

        /// <summary>(hotfix setup-scroll) the smallest size never larger than the monitor's work area (a big Windows scaling makes it small)</summary>
        void FitMinSize()
        {
            var src = PresentationSource.FromVisual(this);
            if (src?.CompositionTarget == null) return;
            if (!WorkArea(new System.Windows.Interop.WindowInteropHelper(this).Handle, out var work, out _)) return;
            var dip = src.CompositionTarget.TransformFromDevice.Transform(new Vector(work.Right - work.Left, work.Bottom - work.Top));
            double w = Math.Min(ShapeW, Math.Floor(dip.X)), h = Math.Min(ShapeH, Math.Floor(dip.Y));
            if (Math.Abs(w - MinWidth) > 0.5) MinWidth = w;
            if (Math.Abs(h - MinHeight) > 0.5) MinHeight = h;
        }

        /// <summary>WM_SIZING: the dragged edge decides, the other side follows the window's shape. WM_GETMINMAXINFO (hotfix setup-scroll):
        /// without a Windows frame (WindowStyle None) maximized covered the whole monitor, the taskbar too: now its work area, on any
        /// side and any scaling; the smallest size within it</summary>
        IntPtr KeepAspect(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp, ref bool handled)
        {
            if (msg == 0x0024)
            {
                if (!WorkArea(hwnd, out var work, out var mon)) return IntPtr.Zero;
                var mm = (MinMaxInfo)System.Runtime.InteropServices.Marshal.PtrToStructure(lp, typeof(MinMaxInfo));
                mm.MaxPosX = work.Left - mon.Left; mm.MaxPosY = work.Top - mon.Top;
                mm.MaxSizeX = work.Right - work.Left; mm.MaxSizeY = work.Bottom - work.Top;
                var src = System.Windows.Interop.HwndSource.FromHwnd(hwnd);
                var dev = src?.CompositionTarget != null ? src.CompositionTarget.TransformToDevice.Transform(new Vector(MinWidth, MinHeight)) : new Vector(MinWidth, MinHeight);
                mm.MinTrackX = Math.Min((int)Math.Ceiling(dev.X), mm.MaxSizeX); mm.MinTrackY = Math.Min((int)Math.Ceiling(dev.Y), mm.MaxSizeY);
                mm.MaxTrackX = Math.Max(mm.MaxTrackX, mm.MaxSizeX); mm.MaxTrackY = Math.Max(mm.MaxTrackY, mm.MaxSizeY);
                System.Runtime.InteropServices.Marshal.StructureToPtr(mm, lp, false);
                handled = true;
                return IntPtr.Zero;
            }
            if (msg != 0x0214) return IntPtr.Zero;
            var r = (Rect32)System.Runtime.InteropServices.Marshal.PtrToStructure(lp, typeof(Rect32));
            double ratio = ShapeW / ShapeH;
            int edge = wp.ToInt32(), w = r.Right - r.Left, h = r.Bottom - r.Top;
            if (edge == 3 || edge == 6) r.Right = r.Left + (int)Math.Round(h * ratio);       // top / bottom: the width follows
            else if (edge == 4 || edge == 5) r.Top = r.Bottom - (int)Math.Round(w / ratio);  // top corners: the top moves
            else r.Bottom = r.Top + (int)Math.Round(w / ratio);                              // left / right / bottom corners
            System.Runtime.InteropServices.Marshal.StructureToPtr(r, lp, false);
            handled = true;
            return (IntPtr)1;
        }

        // ---------------------------------------------------------------- look
        /// <summary>(0.2.18) the size the page is laid out for under the title bar (was the mockup's 1586 x 956: at the window's
        /// smallest size that scaled the text to 0.59, small and blurred; now 0.75)</summary>
        const double DesignW = 1280, DesignH = 748;

        /// <summary>the page scaled to the window, the longer side keeps the extra room</summary>
        void Rescale()
        {
            var host = (FrameworkElement)Scaled.Parent;
            double w = host.ActualWidth - Root.Margin.Left - Root.Margin.Right, h = host.ActualHeight - 36 - Root.Margin.Top - Root.Margin.Bottom;
            if (w <= 0 || h <= 0) return;
            double z = Math.Max(0.55, Math.Min(2.0, Math.Min(w / DesignW, h / DesignH)));
            if (z > 0.97 && z < 1.08) z = 1;          // about the design size: exactly 1 (sharp text), the rest is margin
            if (Math.Abs(z - Zoom.ScaleX) < 0.001) return;
            Zoom.ScaleX = Zoom.ScaleY = z;
            // at zoom 1 the glyphs snap to the pixel grid (Display); scaled, the layout stays even (Ideal)
            TextOptions.SetTextFormattingMode(Scaled, z == 1 ? TextFormattingMode.Display : TextFormattingMode.Ideal);
        }

        /// <summary>letter-spaced caps (TextBlock has no letter spacing): the TextBlocks tagged "sp"</summary>
        static void SpaceOut(DependencyObject root)
        {
            foreach (var o in LogicalTreeHelper.GetChildren(root))
            {
                if (o is TextBlock t && (t.Tag as string) == "sp") t.Text = Spaced(t.Text);
                if (o is DependencyObject d) SpaceOut(d);
            }
        }

        static string Spaced(string s) { return string.Join(" ", s.Select(c => c == ' ' ? " " : c.ToString())); }

        static Brush Res(string key) { return (Brush)Application.Current.Resources[key]; }

        /// <summary>the round status mark: ok (accent, check), warn (amber, !), bad (red, x), busy (ring)</summary>
        static UIElement Mark(string kind, double size = 30)
        {
            var g = new Grid { Width = size, Height = size };
            if (kind == "busy")
            {
                g.Children.Add(new Ellipse { Stroke = Res("Line"), StrokeThickness = 2.5 });
                var arc = new Ellipse { Stroke = Res("Accent"), StrokeThickness = 2.5, StrokeDashArray = new DoubleCollection { 3, 6 }, RenderTransformOrigin = new Point(0.5, 0.5) };
                var rt = new RotateTransform();
                arc.RenderTransform = rt;
                rt.BeginAnimation(RotateTransform.AngleProperty, new System.Windows.Media.Animation.DoubleAnimation(0, 360, TimeSpan.FromSeconds(1.4)) { RepeatBehavior = System.Windows.Media.Animation.RepeatBehavior.Forever });
                g.Children.Add(arc);
                return g;
            }
            var fill = kind == "ok" ? Res("Accent") : kind == "good" ? Res("Good") : kind == "warn" ? Res("Warn") : Res("Bad");
            g.Children.Add(new Ellipse { Fill = fill });
            string geo = kind == "ok" || kind == "good" ? "IcoCheck" : kind == "warn" ? "IcoBang" : "IcoCross";
            g.Children.Add(new Path
            {
                Data = (Geometry)Application.Current.Resources[geo], Stroke = new SolidColorBrush(Color.FromRgb(6, 18, 29)), StrokeThickness = size / 11,
                StrokeStartLineCap = PenLineCap.Round, StrokeEndLineCap = PenLineCap.Round, StrokeLineJoin = PenLineJoin.Round,
                Width = size, Height = size, Stretch = Stretch.None, RenderTransform = new ScaleTransform(size / 24, size / 24)
            });
            return g;
        }

        void Status(string text, string kind)
        {
            StatusText.Text = text;
            StatusMark.Content = Mark(kind, 24);
        }

        void SetState()
        {
            if (game != null)
            {
                StateText.Text = Spaced("GAME RUNNING"); StateDot.Fill = Res("Good");
                PlayButton.IsEnabled = false; PlayText.Text = "RUNNING";
                Status("Game running", "good");
                return;
            }
            if (makingSave)      // (make-save) the game makes the save, hidden: not undone by the file checks ending meanwhile (they call this)
            {
                StateText.Text = Spaced("PREPARING YOUR SAVE"); StateDot.Fill = Res("Accent");
                PlayButton.IsEnabled = false; PlayText.Text = "WAIT";
                Status(Core.MakeSaveText + "... " + (int)makingSaveSince.Elapsed.TotalSeconds + " s", "busy");
                return;
            }
            PlayButton.IsEnabled = true; PlayText.Text = "PLAY";
            if (checks == null) { StateText.Text = Spaced("CHECKING FILES"); StateDot.Fill = Res("Muted"); Status("Checking game files...", "busy"); }
            else if (checks.All(c => c.Ok))
            {
                StateText.Text = Spaced("READY TO PLAY"); StateDot.Fill = Res("Accent");
                if (shadersOk) Status("Game ready", "good");
                else Status("Game ready · shaders not prepared yet", "warn");
            }
            else { StateText.Text = Spaced("NEEDS ATTENTION"); StateDot.Fill = Res("Warn"); Status("The game needs attention: see Game files", "warn"); }
        }

        void RefreshPlayer()
        {
            LeaderboardAccountChanged();
            string n = Core.Nickname.Trim();
            if (Account.SignedIn)
            {
                PlayerName.Text = Account.Me.Username.ToUpperInvariant();
                PlayerTag.Text = Spaced("ARENA#" + Account.Me.Tag);
                ShowAvatar();
                return;
            }
            PlayerName.Text = n == "" ? "OFFLINE" : n.ToUpperInvariant();
            PlayerTag.Text = Spaced("NOT SIGNED IN");
            if (Handoff.Active) { PlayerName.Text = Handoff.Name.ToUpperInvariant(); PlayerTag.Text = Spaced("ONLINE PASS FROM OPENSMASH"); }      // (os-light)
            UidText.Text = n == "" ? "Write a name." : "Player id (from the name): " + Core.UidFromName(n).Substring(0, 16) + "...";
        }

        void RefreshOnline()
        {
            if (!Core.HasOnline) { NetDot.Fill = Res("Dim"); NetText.Text = "This build has no online"; }
            else if (!Core.Online) { NetDot.Fill = Res("Dim"); NetText.Text = "Offline"; }
            else
            {
                NetDot.Fill = Res("Good");
                NetText.Text = "Online";
            }
            bool on = OnlineBox.IsChecked == true && Core.HasOnline;
            OnlineFields.IsEnabled = on;
            OnlineFields.Opacity = on ? 1 : 0.45;
            OnlineHelp.Text = !Core.HasOnline ? "This build of the game has no online." : !on ? "Online off: local play only."
                            : Core.RollbackBlocked1305 ? Core.Rollback1305Text + " Local play is not affected."      // (issue #6)
                            : "Online Ranked finds you an opponent and moves your elo; every online match plays with rollback.";
        }

        void SetPadState()
        {
            int n = Math.Max(xinput, pads.Count);
            if (n > 0)
            {
                PadSub.Text = pads.Count == 1 ? pads[0].Name : n == 1 ? "Connected" : n + " connected";
                PadMark.Content = Mark("ok");
            }
            else { PadSub.Text = "None: keyboard only"; PadMark.Content = Mark("warn"); }
        }

        // ---------------------------------------------------------------- checks and controllers
        void RunChecks()
        {
            checks = null;
            FilesSub.Text = "Checking...";
            FilesMark.Content = Mark("busy");
            SetState();
            Task.Run(() => { var r = Core.CheckFiles(out var mc); return Tuple.Create(r, mc); }).ContinueWith(t =>
            {
                checks = t.Result.Item1; missingCodecs = t.Result.Item2;
                int bad = checks.Count(c => !c.Ok);
                bool shaders = shadersOk = Core.CanPrepare() ? !Core.NeedsPrepare() : !Core.FirstRun();
                FilesSub.Text = bad > 0 ? bad + (bad == 1 ? " problem" : " problems") : shaders ? "Verified" : "Verified, shaders not prepared yet";
                FilesMark.Content = Mark(bad > 0 ? "bad" : shaders ? "ok" : "warn");
                var rows = checks.Select(c => CheckRow(c.Ok, c.Text)).ToList();
                rows.Add(CheckRow(shaders, shaders ? "Shaders prepared" : "Shaders not prepared yet", shaders ? "ok" : "warn"));
                CheckList.ItemsSource = rows;
                RefreshShared();
                SetState();
                if (sharedNote != null && bad == 0) Status(sharedNote, "good");      // (shared game data) the relink at start, after the checks' own line
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        static UIElement CheckRow(bool ok, string text, string kind = null)
        {
            var sp = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 5, 0, 5) };
            sp.Children.Add(Mark(kind ?? (ok ? "ok" : "bad"), 22));
            sp.Children.Add(new TextBlock { Text = text, FontSize = 16, Margin = new Thickness(14, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap, MaxWidth = 560 });
            return sp;
        }

        void FindPads()
        {
            if (game != null) return;
            PadsHelp.Text = "Looking for controllers...";
            Task.Run(() => Core.ListPads()).ContinueWith(t =>
            {
                pads = t.Result;
                FillPads();
                SetPadState();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void FillPads()
        {
            bool was = loading;
            loading = true;
            padGuids = new List<string> { "auto", "none" };
            var names = new List<string> { "Automatic", "None" };
            foreach (var p in pads) { padGuids.Add(p.Guid); names.Add(p.Name); }
            foreach (var v in new[] { Core.Player1, Core.Player2 })
                if (!padGuids.Contains(v)) { padGuids.Add(v); names.Add("(not connected) " + v.Substring(0, Math.Min(8, v.Length))); }
            foreach (var pair in new[] { Tuple.Create(P1Box, Core.Player1), Tuple.Create(P2Box, Core.Player2) })
            {
                pair.Item1.ItemsSource = names.ToList();
                pair.Item1.SelectedIndex = padGuids.IndexOf(pair.Item2);
            }
            PadsHelp.Text = pads.Count == 0 ? "No controller found yet: connect one, it appears by itself." : pads.Count + (pads.Count == 1 ? " controller found." : " controllers found.") + " Automatic: the first one that connects; None: the player has none.";
            loading = was;
            RefreshPads();
        }

        // ---------------------------------------------------------------- settings
        int filledSize = -1, filledVol = -1;      // (0.2.12) the size and volume boxes as FillSettings set them

        void FillSettings()
        {
            NameBox.Text = Core.Nickname;
            OnlineBox.IsChecked = Core.Online;
            OnlineBox.IsEnabled = Core.HasOnline;
            PingBox.IsChecked = Core.Ping;
            MaxPingBox.SelectedIndex = Core.MaxPing / 25;      // (30/12)
            RelayBox.IsChecked = Core.RoomsRelay;
            CrashBox.IsChecked = Core.CrashReports;
            RecMmBox.IsChecked = Core.RecMatchmaking; RecLdnBox.IsChecked = Core.RecLdn; RecArenaBox.IsChecked = Core.RecArena;
            RecLocalBox.IsChecked = Core.RecLocal;
            GcSwitchBox.IsChecked = Core.GcSwitch;
            FillRegions();
            WinBox.SelectedIndex = Core.WindowMode;
            SizeBox.SelectedIndex = Math.Max(0, SizeBox.Items.Cast<ComboBoxItem>().ToList().FindIndex(i => (string)i.Content == Core.WindowSize.Replace(" ", "")));      // (0.2.8) our sizes only
            SizeBox.IsEnabled = Core.WindowMode == 0;
            AspectBox.SelectedIndex = Core.Aspect;
            ShaderBox.SelectedIndex = Core.ShaderLoad;
            WaitBox.SelectedIndex = Core.ShaderWait;      // (0.2.61) graphics.ini shader_wait
            CloseBox.SelectedIndex = Core.CloseToTray ? 1 : 0;
            CompleteBox.SelectedIndex = Core.CompleteSave ? 1 : 0;      // (complete save) BaseSave.Complete
            BgBox.SelectedIndex = Core.StageBg; BgFolder.Visibility = Core.StageBg == 2 ? Visibility.Visible : Visibility.Collapsed;
            FpsBox.IsChecked = Core.Fps;
            KbBox.SelectedIndex = Core.Keyboard;
            DeadZoneSlider.Value = Math.Round(Core.DeadZone * 100); DeadZoneText.Text = (int)DeadZoneSlider.Value + " %";
            OuterZoneSlider.Value = Math.Round(Core.OuterZone * 100); TriggerSlider.Value = Math.Round(Core.TriggerThreshold * 100);      // (0.2.31)
            RumbleBox.IsChecked = Core.Rumble; RumbleSlider.Value = Math.Round(Core.RumbleStrength * 100);
            InvLX.IsChecked = Core.Invert[0]; InvLY.IsChecked = Core.Invert[1]; InvRX.IsChecked = Core.Invert[2]; InvRY.IsChecked = Core.Invert[3];
            FillPadGeneralTexts();
            VolSlider.Value = Math.Max(0, Math.Min(100, Core.Volume)); VolText.Text = (int)VolSlider.Value + " %";      // (0.2.16) steps of 1
            filledSize = SizeBox.SelectedIndex; filledVol = (int)VolSlider.Value;
            FillButtons();
            FillPads();
            RefreshSaves();
            RefreshDlc();
            ControlsFill();      // (0.2.78) the save's name tags, read again (also when the game ends)
        }

        /// <summary>fields -> Core</summary>
        void ReadFields()
        {
            Core.Nickname = NameBox.Text.Trim();
            Core.Online = OnlineBox.IsChecked == true && Core.HasOnline;
            Core.Ping = PingBox.IsChecked == true;
            Core.MaxPing = Math.Max(0, MaxPingBox.SelectedIndex) * 25;
            if (Core.RoomsRelay != (RelayBox.IsChecked == true)) { Core.RoomsRelay = !Core.RoomsRelay; Core.DirectTold = true; }      // (the row says what the others see)
            Core.CrashReports = CrashBox.IsChecked == true;
            Core.RecMatchmaking = RecMmBox.IsChecked == true; Core.RecLdn = RecLdnBox.IsChecked == true; Core.RecArena = RecArenaBox.IsChecked == true;
            Core.RecLocal = RecLocalBox.IsChecked == true;
            Core.GcSwitch = GcSwitchBox.IsChecked == true;
            if (ServerBox.IsEnabled) Regions.Setting = Math.Max(0, ServerBox.SelectedIndex) - 1;      // (server region) 0 = Auto
            Core.WindowMode = Math.Max(0, WinBox.SelectedIndex);
            if (SizeBox.SelectedIndex != filledSize) Core.WindowSize = (SizeBox.SelectedItem as ComboBoxItem)?.Content as string ?? Core.WindowSize;      // (0.2.12) a size set in the game, not in this list, stays
            Core.Aspect = Math.Max(0, AspectBox.SelectedIndex);
            Core.ShaderLoad = Math.Max(0, ShaderBox.SelectedIndex);
            Core.ShaderWait = Math.Max(0, WaitBox.SelectedIndex);
            Core.CloseToTray = CloseBox.SelectedIndex == 1;
            if ((CompleteBox.SelectedIndex == 1) != Core.CompleteSave) Core.CompleteSaveChosen = true;      // (0.2.47) a choice of the player: kept
            Core.CompleteSave = CompleteBox.SelectedIndex == 1;
            Core.StageBg = Math.Max(0, BgBox.SelectedIndex);
            Core.Fps = FpsBox.IsChecked == true;
            Core.Keyboard = Math.Max(0, KbBox.SelectedIndex);
            if ((int)Math.Round(VolSlider.Value) != filledVol) Core.Volume = (int)Math.Round(VolSlider.Value);      // (0.2.12) the game's own volume stays until changed here
            foreach (var cb in btnBoxes) if (cb.SelectedIndex >= 0) Core.Buttons[(string)cb.Tag] = Core.PadSources[cb.SelectedIndex].Item1;
            if (P1Box.SelectedIndex >= 0) Core.Player1 = padGuids[P1Box.SelectedIndex];
            if (P2Box.SelectedIndex >= 0) Core.Player2 = padGuids[P2Box.SelectedIndex];
        }

        bool SaveQuiet()
        {
            ReadFields();
            try { Core.Save(); return true; }
            catch (Exception ex) { Show("Could not save", ex.Message, null, ("OK", null, true)); return false; }
        }

        void RefreshSaves()
        {
            SavesPath.Text = Core.Saves;
            SavesState.Text = Core.HasSave() ? "A save is there." : "Empty: the game makes a new one.";
        }

        void RefreshDlc()
        {
            int n = Core.DlcCount();
            DlcText.Text = n == 0 ? "No DLC active." : n + " DLC active.";
        }

        // (0.2.8) the controller's buttons: one list per game button, the controller's buttons to choose from (Core.Buttons)
        readonly List<ComboBox> btnBoxes = new List<ComboBox>();
        void FillButtons()
        {
            bool was = loading;
            loading = true;
            btnBoxes.Clear();
            var cells = new List<UIElement>();
            foreach (var b in Core.GameButtons)
            {
                var sp = new StackPanel { Margin = new Thickness(0, 0, 18, 12) };
                // (0.2.33) the game button and what it does in Smash's default controls
                string act = !Core.ControlsV2 && PadDiagram.Action.TryGetValue(b.Item1, out var a) && a != "" ? "  ·  " + a : "";      // (0.2.78) in the Controls page the name tag says what it does
                sp.Children.Add(new TextBlock { Text = b.Item2 + act, FontSize = 15, Foreground = Res("Muted"), Margin = new Thickness(0, 0, 0, 4) });
                var cb = new ComboBox { Tag = b.Item1, Width = 330, HorizontalAlignment = HorizontalAlignment.Left, ItemsSource = Core.PadSources.Select(x => x.Item2).ToList() };
                cb.SelectedIndex = Math.Max(0, Core.PadSources.FindIndex(x => x.Item1 == (Core.Buttons.TryGetValue(b.Item1, out var v) ? v : "")));
                cb.SelectionChanged += (s, e) => { Field_Changed(s, e); PadAdvRefresh(); };      // (0.2.78) the Controls page's warning
                btnBoxes.Add(cb);
                sp.Children.Add(cb);
                cells.Add(sp);
            }
            BtnMap.ItemsSource = cells;
            loading = was;
        }

        void BtnReset_Click(object sender, RoutedEventArgs e)
        {
            Core.Buttons = new Dictionary<string, string>(Core.DefaultButtons);
            Core.ButtonExtras.Clear();      // (0.2.78) and the stick presses the Controls page added
            FillButtons();
            SaveQuiet();
            PadAdvRefresh();
            Status("Default buttons back", "good");
        }

        void Vol_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
        {
            if (VolText != null) VolText.Text = (int)Math.Round(e.NewValue) + " %";
            Field_Changed(sender, e);
        }

        /// <summary>(0.2.20) the files of a background are made from the game's the first time one is chosen</summary>
        void Bg_Changed(object sender, SelectionChangedEventArgs e)
        {
            BgFolder.Visibility = BgBox.SelectedIndex == 2 ? Visibility.Visible : Visibility.Collapsed;
            if (loading) return;
            Field_Changed(sender, e);
            if (BgBox.SelectedIndex <= 0 || Core.StagesReady()) return;
            Status("Preparing the stage backgrounds from your game files", "busy");
            Task.Run(() => Core.MakeStages()).ContinueWith(t =>
            {
                Status(t.Result ? "Stage backgrounds ready: used from the next start of the game" : "The stage backgrounds could not be prepared", t.Result ? "good" : "warn");
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void BgFolder_Click(object sender, RoutedEventArgs e)
        {
            try { System.IO.Directory.CreateDirectory(Core.StagesDir); Process.Start("explorer.exe", "\"" + Core.StagesDir + "\""); } catch { }
        }

        void Field_Changed(object sender, RoutedEventArgs e)
        {
            if (loading) return;
            ReadFields();
            RefreshOnline();
        }

        void Name_Changed(object sender, TextChangedEventArgs e)
        {
            if (loading) return;
            ReadFields();
            RefreshPlayer();
        }

        void Online_Changed(object sender, RoutedEventArgs e) { Field_Changed(sender, e); }

        void Win_Changed(object sender, SelectionChangedEventArgs e)
        {
            SizeBox.IsEnabled = WinBox.SelectedIndex == 0;
            Field_Changed(sender, e);
        }

        void Server_Changed(object sender, SelectionChangedEventArgs e)
        {
            if (loading) return;
            Field_Changed(sender, e);
            RegionChanged();      // (MainWindow.Online.cs) Auto chosen: measured again; the texts
        }

        void FindPads_Click(object sender, RoutedEventArgs e) { FindPads(); }

        void OpenSaves_Click(object sender, RoutedEventArgs e)
        {
            System.IO.Directory.CreateDirectory(Core.Saves);
            Core.Open(Core.Saves);
        }

        static string PickFolder(string what)
        {
            using (var d = new System.Windows.Forms.FolderBrowserDialog { Description = what })
                return d.ShowDialog() == System.Windows.Forms.DialogResult.OK ? d.SelectedPath : null;
        }

        void ChangeSaves_Click(object sender, RoutedEventArgs e)
        {
            string p = PickFolder("The game's save folder");
            if (p == null) return;
            Core.Saves = p;
            RefreshSaves();
            SaveQuiet();
        }

        void Import(string from)
        {
            string msg;
            try { msg = Core.ImportSave(from); } catch (Exception ex) { msg = ex.Message; }
            RefreshSaves();
            Show("Saves", msg, null, ("OK", null, true));
        }

        void Ryujinx_Click(object sender, RoutedEventArgs e)
        {
            string f = Core.FindRyujinxSave();
            if (f != null) Import(f);
            else Show("Saves", "No Smash save found in Ryujinx (%APPDATA%\\Ryujinx\\bis\\user\\save). Use Import from folder.", null, ("OK", null, true));
        }

        void ImportFolder_Click(object sender, RoutedEventArgs e)
        {
            string p = PickFolder("The folder holding save_data (or system_data.bin): from Ryujinx, yuzu and similar, or from a console dump");
            if (p != null) Import(p);
        }

        void Dlc_Click(object sender, RoutedEventArgs e)
        {
            string p = PickFolder("The folder with the dumps of YOUR Smash DLC (files with [01006A800016Fxxx] in the name)");
            if (p == null) return;
            int n = 0;
            try { n = Core.ActivateDlc(p); } catch (Exception ex) { Show("DLC", ex.Message, null, ("OK", null, true)); return; }
            RefreshDlc();
            if (n == 0) Show("DLC", "No Smash DLC recognised from the file names.", null, ("OK", null, true));
        }

        void DlcOff_Click(object sender, RoutedEventArgs e) { Core.ClearDlc(); RefreshDlc(); }

        void Recheck_Click(object sender, RoutedEventArgs e) { RunChecks(); }

        void OpenLog_Click(object sender, RoutedEventArgs e)
        {
            if (System.IO.File.Exists(Core.GameLog)) Process.Start("notepad.exe", "\"" + Core.GameLog + "\"");
        }

        // ---------------------------------------------------------------- navigation
        void ShowPage(UIElement page)
        {
            foreach (var p in new UIElement[] { PageHome, PageReplays, PageLeaderboard, PageCommunity, PageChanges, PageSettings }) p.Visibility = p == page ? Visibility.Visible : Visibility.Collapsed;
            if (page != PageSettings) { SaveQuiet(); PadLiveStop(); }
            else if (PadPageShown()) PadLiveStart();
        }

        void Tab_Checked(object sender, RoutedEventArgs e)
        {
            if (PageHome == null) return;
            ShowPage(sender == TabReplays ? PageReplays : sender == TabLeaderboard ? PageLeaderboard : sender == TabCommunity ? PageCommunity : sender == TabChanges ? PageChanges : sender == TabSettings ? (UIElement)PageSettings : PageHome);
            if (sender == TabReplays) ReplaysShown();
            if (sender == TabChanges) ChangesShown();
            if (sender == TabLeaderboard) LeaderboardShown();
            if (sender == TabHome || sender == TabLeaderboard || sender == TabSettings) LoadMyRanked(false);      // (0.2.53) the badge, Settings > Account
        }

        void Section_Checked(object sender, RoutedEventArgs e)
        {
            if (BoxPlayer == null) return;
            var map = new Dictionary<object, UIElement> { { SecPlayer, BoxPlayer }, { SecOnline, BoxOnline }, { SecReplays, BoxReplays }, { SecVideo, BoxVideo }, { SecBench, BoxBench }, { SecAudio, BoxAudio }, { SecPads, BoxPads }, { SecControls, Core.ControlsV3 ? BoxControls3 : BoxControls }, { SecSaves, BoxSaves }, { SecDlc, BoxDlc }, { SecFiles, BoxFiles }, { SecLauncher, BoxLauncher }, { SecHelp, BoxHelp } };
            foreach (var kv in map) kv.Value.Visibility = kv.Key == sender ? Visibility.Visible : Visibility.Collapsed;
            if (Core.ControlsV3) BoxControls.Visibility = Visibility.Collapsed;      // (v3: BoxControls3 is the Controls tab's box)
            if (PadPageShown()) PadLiveStart(); else PadLiveStop();
            if (sender == SecBench) BenchShow();      // (0.2.58) MainWindow.Bench.cs
            if (sender == SecControls) ControlsFill();      // (0.2.78) the save as it is now
        }

        void OpenSettings(RadioButton section)
        {
            section.IsChecked = true;
            TabSettings.IsChecked = true;
        }

        /// <summary>--page replays | leaderboard | community | setup[:shared] | settings[:player|online|video|controllers|saves|dlc|files] (for screenshots)</summary>
        void OpenFromArgs()
        {
            var args = Environment.GetCommandLineArgs();
            int sz = Array.IndexOf(args, "--size");              // --size <width>x<height> (screenshots at a given window size)
            if (sz > 0 && sz + 1 < args.Length)
            {
                var wh = args[sz + 1].Split('x');
                if (wh.Length == 2 && double.TryParse(wh[0], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double sw) && double.TryParse(wh[1], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double sh)) { WindowState = WindowState.Normal; Width = sw; Height = sh; }
            }
            int i = Array.IndexOf(args, "--page");
            if (i < 0 || i + 1 >= args.Length) return;
            var parts = args[i + 1].Split(':');
            if (parts[0] == "replays") TabReplays.IsChecked = true;
            else if (parts[0] == "leaderboard" && TabLeaderboard.Visibility == Visibility.Visible) TabLeaderboard.IsChecked = true;
            else if (parts[0] == "community") TabCommunity.IsChecked = true;
            else if (parts[0] == "changes") TabChanges.IsChecked = true;
            else if (parts[0] == "setup")      // (hotfix) stage 2 as it looks, nothing scanned or run
            {
                SetupOverlay.Visibility = Visibility.Visible; ShowSetupFiles(false);
                // (shared game data) setup:shared = the one-time OpenSmash question over it, as a first setup shows it (when OpenSmash is found)
                if (parts.Length > 1 && parts[1] == "shared") { var cand = SharedData.Candidate(); if (cand != null) SharedAsk(cand, yes => { CheckSetupFields(); }); }
            }
            else if (parts[0] == "sendlogs") AskSendLogs();      // (0.2.73) the Send logs window (screenshots)
            else if (parts[0] == "error") ShowLauncherError("Object reference not set to an instance of an object.", LauncherCrash.LogPath, null);      // (0.2.73) the error window as it looks (screenshots: nothing sent)
            else if (parts[0] == "settings")
            {
                var secs = new Dictionary<string, RadioButton> { { "player", SecPlayer }, { "online", SecOnline }, { "replays", SecReplays }, { "video", SecVideo }, { "benchmark", SecBench }, { "controllers", SecPads }, { "controls", SecControls }, { "saves", SecSaves }, { "dlc", SecDlc }, { "files", SecFiles }, { "launcher", SecLauncher }, { "help", SecHelp } };
                if (Core.ControlsV3) secs["controllers"] = SecControls;      // (v3) one Controls tab
                OpenSettings(parts.Length > 1 && secs.ContainsKey(parts[1]) ? secs[parts[1]] : SecPlayer);
            }
        }

        void Home_Click(object sender, RoutedEventArgs e) { if (App.OsPage == null) TabHome.IsChecked = true; }      // (os-protocol-v2: a page for OpenSmash has no Home)
        void Gear_Click(object sender, RoutedEventArgs e) { OpenSettings(SecPlayer); }
        void Configure_Click(object sender, RoutedEventArgs e) { OpenSettings(SecOnline); }
        void Profile_Click(object sender, RoutedEventArgs e) { OpenSettings(SecPlayer); }
        void Controller_Click(object sender, RoutedEventArgs e) { OpenSettings(Core.ControlsV3 ? SecControls : SecPads); FindPads(); }
        void Files_Click(object sender, RoutedEventArgs e) { OpenSettings(SecFiles); }
        void Community_Click(object sender, RoutedEventArgs e) { Core.Open(Core.CommunityDiscord); }      // (0.2.51) the home card: the OpenSmash-Ultimate Discord
        void Changes_Click(object sender, RoutedEventArgs e) { TabChanges.IsChecked = true; }      // (0.2.34) the home page's What's new card
        void Site_Click(object sender, RoutedEventArgs e) { Core.Open(Core.Site); }
        void Project_Click(object sender, RoutedEventArgs e) { Core.Open(Core.Site + "project"); }
        void Started_Click(object sender, RoutedEventArgs e) { Core.Open(Core.Site + "getting-started"); }
        void Recomp_Click(object sender, RoutedEventArgs e) { Core.Open("https://github.com/OpenSmash-Ultimate/ssbu-recomp"); }
        void FrameData_Click(object sender, RoutedEventArgs e) { Core.Open("https://ultimateframedata.com/"); }

        /// <summary>(hotfix setup-scroll) PreviewMouseWheel of a scrolling page (setup, dialog): a text box or list inside it that can
        /// still scroll that way scrolls; anything else (a text box swallows the wheel even when it has nothing to scroll) scrolls the page</summary>
        void WheelToOuter(object sender, System.Windows.Input.MouseWheelEventArgs e)
        {
            var outer = (ScrollViewer)sender;
            for (var d = e.OriginalSource as DependencyObject; d != null && d != outer;
                 d = d is Visual || d is System.Windows.Media.Media3D.Visual3D ? VisualTreeHelper.GetParent(d) : LogicalTreeHelper.GetParent(d))
            {
                if (d is ScrollViewer sv && sv.ScrollableHeight > 0 && (e.Delta > 0 ? sv.VerticalOffset > 0 : sv.VerticalOffset < sv.ScrollableHeight)) return;
            }
            outer.ScrollToVerticalOffset(outer.VerticalOffset - e.Delta / 120.0 * 48);
            e.Handled = true;
        }

        void Minimize_Click(object sender, RoutedEventArgs e) { WindowState = WindowState.Minimized; }
        void Maximize_Click(object sender, RoutedEventArgs e) { WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized; }
        void Close_Click(object sender, RoutedEventArgs e) { Close(); }

        // ---------------------------------------------------------------- dialog
        /// <summary>a modal card over the window; each button: (label, action or null, primary?)</summary>
        void Show(string title, string text, IEnumerable<string> list, params (string label, Action act, bool primary)[] buttons)
        {
            DialogTitle.Text = title.ToUpperInvariant();
            DialogText.Text = text ?? "";
            DialogText.Visibility = string.IsNullOrEmpty(text) ? Visibility.Collapsed : Visibility.Visible;
            DialogExtra.Content = null;
            DialogList.ItemsSource = list?.Select(l => new TextBlock { Text = l, FontFamily = new FontFamily("Consolas"), FontSize = 13, Foreground = Res("Muted"), TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 2, 0, 2) }).ToList();
            DialogButtons.Children.Clear();
            foreach (var b in buttons)
            {
                var btn = new Button { Content = b.label, Height = 44, Margin = new Thickness(10, 0, 0, 0), MinWidth = 110, FontSize = 16, Padding = new Thickness(22, 0, 22, 0) };
                if (b.primary)
                {
                    btn.Style = (Style)Application.Current.Resources["Primary"];
                    btn.Content = new TextBlock { Text = b.label, FontSize = 16, FontWeight = FontWeights.SemiBold, Foreground = new SolidColorBrush(Color.FromRgb(6, 18, 29)), Margin = new Thickness(22, 0, 22, 0) };
                }
                else btn.Style = (Style)Application.Current.Resources["Outline"];
                var act = b.act;
                btn.Click += (s, e) => { Dialog.Visibility = Visibility.Collapsed; act?.Invoke(); };
                DialogButtons.Children.Add(btn);
            }
            Dialog.Visibility = Visibility.Visible;
        }

        // ---------------------------------------------------------------- play
        void Play_Click(object sender, RoutedEventArgs e)
        {
            if (App.OsPage != null) return;      // (os-protocol-v2) a page for OpenSmash: no PLAY (MainWindow.OsPage.cs)
            if (makingSave) return;      // (make-save) the save is being made: PLAY goes on by itself after it
            if (!SaveQuiet()) return;
            if (Core.GameRunning()) { Show("Already running", "The game is already open.", null, ("OK", null, true)); return; }
            if (SharedEnsure(() => Play_Click(sender, e), true)) return;      // (shared game data) OpenSmash changed its files: linked again first
            if (Core.Online && Core.HasOnline && Core.OldGame != null) { ShowOldGame(true); return; }
            var bad = Core.CheckOnline();
            if (bad.Count > 0) { Show("Online settings", null, bad, ("Open settings", () => OpenSettings(SecOnline), true), ("Cancel", null, false)); return; }
            if (Core.Online && Core.HasOnline && BenchPass.GateEnabled)
            {
                var gate = Bench.CheckPass();
                if (!gate.Ok)
                {
                    Show("60 FPS Benchmark Required",
                         gate.Reason + "\n\nThe game will open and automatically walk through the menus to run a short test match (your controller and keyboard input are disabled until it closes). If your current settings fall short of 60 FPS, Arena will automatically test lighter settings and let you apply them.",
                         null,
                         ("Run Benchmark", () => { OpenSettings(SecBench); BenchRun_Click(null, null); }, true),
                         ("Play Offline", () => { Core.Online = false; OnlineBox.IsChecked = false; if (SaveQuiet()) Play_Click(sender, e); }, false),
                         ("Cancel", null, false));
                    return;
                }
            }
            if (Core.Online && Core.HasOnline && !Core.DirectTold)      // said once, before the first game that can connect two players directly
            {
                Action<bool> told = relay => { Core.DirectTold = true; RelayBox.IsChecked = relay; if (SaveQuiet()) Play_Click(sender, e); };
                Show("Rooms are now direct", "In online rooms the players now connect directly when they can, which lowers the delay. The other player's PC then knows your internet address (IP). " +
                     "With \"Always use the relay\" everything goes through the Arena server, as before, and nobody receives it.\n\nOnline Ranked always goes through the server. You can change this in Settings > Online.", null,
                     ("Always use the relay", () => told(true), false), ("OK, play", () => told(false), true));
                return;
            }
            if (checks == null) { Status("Still checking the game files...", "busy"); return; }
            Action go = () =>
            {
                if (Core.CanPrepare() && Core.NeedsPrepare() && !Core.PrepWasSilent) { StartPrep(true); return; }      // the shaders first, here, with progress: the game then starts without the long wait
                Start();
            };
            var badFiles = checks.Where(c => !c.Ok).ToList();
            if (badFiles.Any(c => c.Text == Core.ArenaMenuMissingText) && !Core.Competitive)
            {
                bool fix = FileCheck.HasList && FileCheck.CanRepair;      // (never "Play anyway" here)
                Show("Arena's rules are missing", Core.CompetitiveMissingText, null,
                     fix ? ("Check and repair", (Action)(() => { OpenSettings(SecFiles); FileCheck_Click(null, null); }), true)
                         : ("Run the setup again", (Action)(() => { OpenSettings(SecFiles); Reinstall_Click(null, null); }), true),
                     ("Cancel", null, false));
                return;
            }
            if (badFiles.Count == 1 && badFiles[0].Text == Core.ArenaMenuMissingText)
            {
                // (0.2.50) a player's game started with the original menu: the Arena menu folder was gone and the launcher said nothing
                bool canCheck = FileCheck.HasList && FileCheck.CanRepair;
                Show("Arena menu missing",
                     "The Arena menu files are missing from the game folder, so the game would start with the original Smash menu instead of Arena's. " +
                     "The launcher tried to make them from your game dump and could not (" + Core.ArenaMenuOffReason() + "; details in build\\logs\\arena_menu.log). " +
                     "An antivirus that moved the files, or a dump that was moved or deleted, can cause this. " +
                     (canCheck ? "Check and repair tries again." : "Running the setup again makes them again."), null,
                     canCheck ? ("Check and repair", (Action)(() => { OpenSettings(SecFiles); FileCheck_Click(null, null); }), true)
                              : ("Run the setup again", (Action)(() => { OpenSettings(SecFiles); Reinstall_Click(null, null); }), true),
                     ("Play anyway", () => { Core.Ticket = null; go(); }, false));
                return;
            }
            if (badFiles.Count > 0)
            {
                bool onlyCodecs = badFiles.Count == missingCodecs.Count && missingCodecs.Count > 0;
                if (onlyCodecs)
                    Show("Missing video codecs", "The opening movie needs these Microsoft Store packages; without them the game starts on a black screen.",
                         missingCodecs.Select(m => m.Split('|')[1]),
                         ("Install", InstallCodecs, true), ("Cancel", null, false));
                else Show("The game is not ready", null, badFiles.Select(c => c.Text), ("Game files", () => OpenSettings(SecFiles), true), ("Cancel", null, false));
                return;
            }
            Core.Ticket = null;
            if (WarnSmartAppControl(false, () => Play_Click(sender, e))) return;      // (fix/0290-install) SmartAppControl.cs
            if (CheckGameCode(go)) return;      // (online-mm 15/11) a game DLL from other sources: repaired first (or played as it is)
            go();      // (0.2.37) the online pass is asked in Start, after the shader preparation: just before the game starts
        }

        // ---------------------------------------------------------------- account (Account.cs)
        void ResumeAccount()
        {
            Status("Signing in...", "busy");
            Task.Run(() => { bool ok = Account.Resume(out var err); return Tuple.Create(ok, err); }).ContinueWith(t =>
            {
                ApplyAccount();
                SetState();
                AdoptRunningGame();
                // (a launcher opened on a replay or a page is a tool's, App.OnlyLauncher: no sign-in screen over it)
                bool tool = Environment.GetCommandLineArgs().Any(x => x == "--replay" || x == "--page");
                accountChecked = true;      // (os-light) MainWindow.PlayRanked.cs waits for it
                // (os-light) an online pass handed over by OpenSmash (Handoff.cs): no sign-in asked, the pass is used
                if (!t.Result.Item1 && !tool && !Handoff.Active) ShowLogin(t.Result.Item2 != null ? "Cannot reach the Arena server: " + t.Result.Item2 : null);
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        /// <summary>the account into the window: the player card, Settings > Player, the online state</summary>
        void ApplyAccount()
        {
            bool on = Account.SignedIn;
            AccountBox.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
            OfflineBox.Visibility = on ? Visibility.Collapsed : Visibility.Visible;
            if (on)
            {
                AccountName.Text = Account.Me.Display.ToUpperInvariant();
                AccountEmail.Text = Account.Me.Email;
                Core.Nickname = Account.Me.Username;
            }
            RefreshPlayer();
            RefreshOnline();
            if (PageReplays.Visibility == Visibility.Visible && ReplayViewer.Visibility != Visibility.Visible) LoadReplays();
            LoadMyRanked(true);         // (0.2.53) signed in, out or resumed: the ranked badge (MainWindow.Ranked.cs)
        }

        void ShowLogin(string error = null)
        {
            LoginError.Text = error ?? "";
            LoginError.Visibility = string.IsNullOrEmpty(error) ? Visibility.Collapsed : Visibility.Visible;
            LoginOverlay.Visibility = Visibility.Visible;
            LoginButton.Focus();
        }

        System.Threading.CancellationTokenSource browserLogin;

        /// <summary>sign-in in the browser (Account.SignInWithBrowser): ssbuarena.com/launcher, with its CAPTCHA; a second press
        /// starts it again (a new page, the old wait is dropped)</summary>
        void Login_Click(object sender, RoutedEventArgs e)
        {
            browserLogin?.Cancel();
            var cts = browserLogin = new System.Threading.CancellationTokenSource();
            LoginError.Visibility = Visibility.Collapsed;
            LoginWaiting.Visibility = Visibility.Visible;
            LoginButtonText.Text = "OPEN AGAIN";
            Task.Run(() => Account.SignInWithBrowser(cts.Token)).ContinueWith(t =>
            {
                var error = t.Exception;                          // (fix/install-launcher-errors) always observed: a cancelled wait is no crash
                if (cts.IsCancellationRequested) return;          // a newer attempt took over
                browserLogin = null;
                LoginWaiting.Visibility = Visibility.Collapsed;
                LoginButtonText.Text = "SIGN IN";
                if (t.IsFaulted) { ShowLogin(t.Exception.GetBaseException().Message); return; }
                LoginOverlay.Visibility = Visibility.Collapsed;
                ApplyAccount();
                SetState();
                Status("Signed in as " + Account.Me.Display, "good");
                Activate();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }
        void CreateAccount_Click(object sender, RoutedEventArgs e) { Core.Open(Account.SignUpPage); }
        void ManageAccount_Click(object sender, RoutedEventArgs e) { Core.Open(Account.AccountPage); }
        void ShowLogin_Click(object sender, RoutedEventArgs e) { ShowLogin(); }

        void PlayOffline_Click(object sender, RoutedEventArgs e)
        {
            browserLogin?.Cancel(); browserLogin = null;
            LoginWaiting.Visibility = Visibility.Collapsed; LoginButtonText.Text = "SIGN IN";
            LoginOverlay.Visibility = Visibility.Collapsed;
            Status("Offline: local play only", "warn");
            RefreshOnline();
        }

        void SignOut_Click(object sender, RoutedEventArgs e)
        {
            Account.SignOut();
            ApplyAccount();
            ShowLogin();
        }

        void InstallCodecs()
        {
            Status("Installing video codecs...", "busy");
            var codecs = missingCodecs.ToList();
            // (fix/launcher-no-store) no winget and no Store: a message with what to install by hand instead of closing
            Task.Run(() => codecs.Where(c => Core.InstallCodec(c.Split('|')[0]) == CodecInstall.Result.Failed).ToList())
                .ContinueWith(t =>
                {
                    RunChecks();
                    var failed = t.IsFaulted ? codecs : t.Result;
                    if (failed.Count > 0) { Status("Video codecs not installed", "warn"); Show("Install the video codecs by hand", CodecInstall.ManualText(failed), null, ("OK", null, true)); }
                }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        // ---------------------------------------------------------------- updates (Updater.cs)
        Process updating;
        Release release;
        List<string> updSteps = new List<string>();
        internal static readonly System.Text.RegularExpressions.Regex UpdField = new System.Text.RegularExpressions.Regex("\"(\\w+)\":\\s*(?:\"([^\"]*)\"|(-?[\\d.]+)|(true|false))");

        /// <summary>at every start: the latest release (in the background); then a newer launcher, the game's update or the
        /// first install. Offline or no release: the launcher goes on as it is.</summary>
        void CheckUpdates()
        {
            if (UpdateWindow.Checked)      // (0.2.12) the update window made the check and the updates: only what it left (the game was running)
            {
                release = UpdateWindow.Release;
                if (Core.OldGame != null) { ShowOldGame(false); return; }
                if (release != null && UpdateWindow.GameLeft && Updater.GameOutdated(release) && System.IO.File.Exists(Core.Exe)) UpdateGame();
                return;
            }
            Updater.CleanUp();
            try { System.IO.File.Delete(System.IO.Path.Combine(Core.Repo ?? System.IO.Path.GetDirectoryName(Updater.ExePath), Core.Repo != null ? @"build\launcher_update.log" : "launcher_update.log")); } catch { }
            Updater.Log("launcher " + Updater.Current + ", repo " + (Core.Repo ?? "(not installed)") + ", build " + Core.Build + (Updater.DevCopy ? ", git checkout" : ""));
            // (fix/setup-0278, SSBU_ARENA_CFG_GUARD) the settings folder could not be made (a file named "config" there): said, no crash
            if (Core.CfgProblem != null)
            {
                Updater.Log("settings folder: " + Core.CfgProblem + (Updater.Installed ? "" : " (not installed yet: not needed here)"));
                if (Updater.Installed) Show("Settings folder", Core.CfgProblem, null, ("OK", null, true));
            }
            if (Updater.Off)
            {
                Updater.Log("SSBU_ARENA_UPDATE=off");
                if (Core.Repo != null && Core.OldGame != null) { ShowOldGame(false); return; }
                // an install whose game is not built yet gets its setup screen without the release check too
                if (Core.Repo != null && !Updater.DevCopy && !System.IO.File.Exists(Core.Exe)) StartSetup(false);
                return;
            }
            // a portable copy (build\ beside dump\romfs, no sources to update: crea_pacchetto.py): it plays as it is
            if (Core.Portable && Core.Repo == null) { Updater.Log("portable copy: no install, no updates"); return; }
            Task.Run(() => { try { return Updater.Latest(); } catch (Exception ex) { Updater.Log("release check failed: " + ex.Message); return null; } }).ContinueWith(t =>
            {
                release = t.Result;
                if (release != null)
                    Updater.Log("latest release " + release.Tag + " (version " + release.Version + ", commit " + release.Commit + "); installed commit " +
                                (Updater.Installed ? Updater.InstalledCommit() ?? "unknown" : "-") + "; game exe " + (System.IO.File.Exists(Core.Exe) ? "there" : "missing"));
                if (!Updater.Installed)
                {
                    if (release == null) Show("SSBU Arena", "The first install downloads SSBU Arena from GitHub: " + (Updater.LastCheckError ?? "no release found.") + " Check the internet connection and start the launcher again.", null, ("OK", null, true));
                    else if (Environment.GetCommandLineArgs().Contains("--install")) StartSetup(true);      // (fix/install-launcher-errors) moved to a folder of its own: the install goes on
                    // (fix/setup-0278, SSBU_ARENA_SHELL_FOLDER) right in Downloads / Desktop / Documents...: the offer of a folder of its own first,
                    // not "is installed in this folder: Downloads"
                    else if (ShellFolderProblem() != null) OfferOwnFolder(ShellFolderProblem());
                    else Show("Install SSBU Arena", "SSBU Arena " + release.Version + " is installed in this folder:\n" + System.IO.Path.GetDirectoryName(Updater.ExePath) +
                              "\n\nThe setup then asks for your own game files (about 25 GB of space).", null, ("Install", () => StartSetup(true), true), ("Not now", null, false));
                    return;
                }
                if (release == null && Updater.LastCheckError != null && !Updater.DevCopy) Status("Could not check for updates: " + Updater.LastCheckError, "warn");      // (OpenSmash #480)
                // installed but not finished (the setup was stopped or failed): its screen again, it goes on from where it was
                if (!Updater.DevCopy && !System.IO.File.Exists(Core.Exe)) { StartSetup(false); return; }
                // (a new launcher first: it is the one that knows how to move the game)
                if (Core.OldGame != null && (release == null || Updater.DevCopy || !Updater.LauncherOutdated(release))) { ShowOldGame(false); return; }
                // (online-mm 15/11) no update to run: is the game DLL the one this exe expects? (an update runs its own build)
                if (release == null || Updater.DevCopy || (!Updater.LauncherOutdated(release) && !Updater.GameOutdated(release))) CheckGameCode(null);
                if (release == null || Updater.DevCopy) return;
                if (Updater.LauncherOutdated(release)) { UpdateLauncher(); return; }
                if (Updater.GameOutdated(release))
                {
                    if (!System.IO.File.Exists(Core.Exe)) return;     // the install is not finished: its installer does it
                    UpdateGame();
                }
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        /// <summary>(fix/setup-0278) the exe's folder is one of the user's own folders (InstallFolder.ShellFolder) and so refused: why, else null</summary>
        static string ShellFolderProblem()
        {
            string d = System.IO.Path.GetDirectoryName(Updater.ExePath);
            return InstallFolder.ShellFolder(d) != null ? InstallFolder.Problem(d) : null;
        }

        void UpdateLauncher()
        {
            Status("Updating the launcher to " + release.Version, "busy");
            Task.Run(() => Updater.ReplaceLauncher(release)).ContinueWith(t =>
            {
                if (t.Exception == null) { SaveQuiet(); Application.Current.Shutdown(); return; }
                Status("The launcher could not update itself: " + t.Exception.GetBaseException().Message, "warn");
                if (Updater.GameOutdated(release) && System.IO.File.Exists(Core.Exe)) UpdateGame();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        void ShowBusy(string title, string detail, string note)
        {
            TabHome.IsChecked = true;
            PlayButtons.Visibility = Visibility.Collapsed; PrepPanel.Visibility = Visibility.Visible; PrepCancel.Visibility = Visibility.Collapsed;
            PrepTitle.Text = title; PrepPct.Text = "0%"; SetPrepBar(0);
            PrepDetail.Text = detail; PrepEta.Text = ""; PrepNote.Text = note; PrepNote.Visibility = string.IsNullOrEmpty(note) ? Visibility.Collapsed : Visibility.Visible;
            StateText.Text = Spaced(title); StateDot.Fill = Res("Accent");
        }

        void HideBusy()
        {
            PrepPanel.Visibility = Visibility.Collapsed; PrepCancel.Visibility = Visibility.Visible; PlayButtons.Visibility = Visibility.Visible;
            SetState();
        }

        void UpdateGame() { UpdateGame(0); }

        void UpdateGame(int attempt)
        {
            // the launcher's own short runs of the game (FindPads: --pad-list at the start) count as running: wait for them
            // (fix/0281: GameExeInUse, since GameRunning no longer counts the controller probes)
            if (updating == null && prep == null && game == null && Core.GameExeInUse() && attempt < 20)
            {
                var again = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
                again.Tick += (s, e) => { again.Stop(); UpdateGame(attempt + 1); };
                again.Start();
                return;
            }
            if (updating != null || prep != null || game != null || Core.GameExeInUse())
            {
                Updater.Log("game update not started: " + (updating != null ? "already updating" : prep != null ? "shaders being prepared" : "the game is running"));
                if (updating == null && game == null && prep == null) Status("Close the game to update SSBU Arena to " + release.Version, "warn");
                return;
            }
            if (Core.OldGame != null) { ShowOldGame(false); return; }
            Updater.Log("game update: scripts\\install.py (log: build\\update_last.log)");
            ShowBusy("UPDATING", "Downloading " + release.Tag + "...", "SSBU Arena " + release.Version + ": the game starts as soon as it is done.");
            Status("Updating SSBU Arena to " + release.Version, "busy");
            updSteps.Clear();
            try { updating = Updater.RunGameUpdate(l => Dispatcher.BeginInvoke(new Action(() => UpdateLine(l))), c => Dispatcher.BeginInvoke(new Action(() => UpdateEnded(c)))); }
            catch (Exception ex) { updating = null; HideBusy(); Show("Update", ex.Message, null, ("OK", null, true)); }
        }

        /// <summary>install.py's "##ssbu {json}" lines: the plan (step ids), each step's start, the progress inside a step</summary>
        void UpdateLine(string l)
        {
            if (!l.StartsWith("##ssbu ")) return;
            var v = new Dictionary<string, string>();
            foreach (System.Text.RegularExpressions.Match m in UpdField.Matches(l))
                v[m.Groups[1].Value] = m.Groups[2].Success ? m.Groups[2].Value : m.Groups[3].Success ? m.Groups[3].Value : m.Groups[4].Value;
            v.TryGetValue("ev", out var ev);
            if (ev == "plan") { foreach (System.Text.RegularExpressions.Match m in new System.Text.RegularExpressions.Regex("\"id\":\\s*\"([^\"]+)\"").Matches(l)) updSteps.Add(m.Groups[1].Value); return; }
            if (!v.TryGetValue("id", out var id)) return;
            int i = Math.Max(0, updSteps.IndexOf(id)), n = Math.Max(1, updSteps.Count);
            double inside = 0;
            if (ev == "progress" && double.TryParse(v.ContainsKey("done") ? v["done"] : "0", System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var d)
                && double.TryParse(v.ContainsKey("total") ? v["total"] : "0", System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var tot) && tot > 0)
                inside = Math.Min(1, d / tot);
            if (ev == "step" && v.TryGetValue("state", out var st) && st != "start") inside = 1;
            double f = (i + inside) / n;
            PrepPct.Text = (int)(f * 100) + "%";
            SetPrepBar(f);
            if (ev == "step" && v.TryGetValue("state", out var s2) && s2 == "start") PrepDetail.Text = UpdateStepName(id);
            var files = UpdateProgress.Detail(ev, id, v);      // (0.2.93) "Rebuilding the game: N / M files" in a long compile
            if (files != null) PrepDetail.Text = files;
        }

        internal static string UpdateStepName(string id)
        {
            switch (id)
            {
                case "update": return "Downloading the new version";
                case "precheck": return "Checking this PC";
                case "packages": case "tools": case "media": return "Getting the tools";
                case "inputs": case "dump": case "dlc": return "Checking the game files";
                case "build": case "compile": case "nro": case "link": case "lift": return "Rebuilding the changed parts";
                case "rollback": return "Removing the old build";
                case "unblock": case "shortcuts": return "Finishing";
                default: return "Updating (" + id + ")";
            }
        }

        void UpdateEnded(int code)
        {
            updating = null;
            HideBusy();
            Core.Load();
            RunChecks();
            if (code == 0) { Status("SSBU Arena updated to " + release.Version, "good"); return; }
            Show("Update failed", "SSBU Arena could not update to " + release.Version + " (exit code " + code + "). The game you had is still there. Last lines of build\\update_last.log:",
                 Updater.UpdateLogTail(8), ("Try again", () => UpdateGame(), false), ("OK", null, true));
        }

        // ---------------------------------------------------------------- shader preparation
        Process prep;
        bool prepThenPlay, prepCancelled;
        // (0.2.8) progress and time left, worked out here from two counts the game prints: the stage libraries (the first
        // ~2.5 min of a fresh preparation, when the shader count hardly moves) and the shaders done. Each is weighed by
        // the seconds it took per item in a measured fresh preparation (owner's PC: 8602 libraries at ~64 / s, then 42382
        // shaders at ~85 / s, the first ~2300 of them almost free), so the bar moves with time; the time left is that work
        // times this PC's measured speed (with 60 s of "reference speed" as a start, so the first minute is not a guess),
        // smoothed, counting down by itself. A stopped preparation goes on from its records (runtime/nvn_vk_m4.c).
        const double PrepLibs = 8602, PrepJobs = 42382, PrepJobsFree = 2300, PrepLibRate = 64, PrepJobRate = 85;
        bool prepAgain; long prepLibs; double prepW0 = -1, prepBar, prepEtaShown = -1; DateTime prepT0, prepEtaAt;
        static readonly System.Text.RegularExpressions.Regex PrepLibsRx = new System.Text.RegularExpressions.Regex(@"nvn_vk_prep: progress: .*stage libraries (\d+)");
        static readonly System.Text.RegularExpressions.Regex PrepField = new System.Text.RegularExpressions.Regex("\"(\\w+)\":(?:\"([^\"]*)\"|(-?\\d+))");

        /// <summary>the game prepares the shaders hidden (Core.StartPrepare); the hero shows the progress; thenPlay: the
        /// match starts when it is done</summary>
        int prepStuck;
        void StartPrep(bool thenPlay, bool again = false, int stuck = 0)
        {
            if (prep != null || game != null) return;
            if (Core.GameRunning()) { Show("Already running", "Close the game first.", null, ("OK", null, true)); return; }
            prepThenPlay = thenPlay; prepCancelled = false; prepAgain = again; prepStuck = stuck;
            prepLibs = 0; prepW0 = -1; prepBar = 0; prepEtaShown = -1;
            TabHome.IsChecked = true;
            PlayButtons.Visibility = Visibility.Collapsed; PrepPanel.Visibility = Visibility.Visible;
            PrepTitle.Text = "PREPARING SHADERS"; PrepPct.Text = "0%"; SetPrepBar(0);
            PrepDetail.Text = "Starting the game in the background..."; PrepEta.Text = "";
            PrepNote.Text = ""; PrepNote.Visibility = Visibility.Collapsed;
            StateText.Text = Spaced("PREPARING SHADERS"); StateDot.Fill = Res("Accent");
            Status("Preparing the shaders", "busy");
            try { prep = Core.StartPrepare(l => Dispatcher.BeginInvoke(new Action(() => PrepLine(l))), c => Dispatcher.BeginInvoke(new Action(() => PrepEnded(c)))); }
            catch (Exception ex) { prep = null; PrepPanel.Visibility = Visibility.Collapsed; PlayButtons.Visibility = Visibility.Visible; SetState(); Show("Could not prepare the shaders", ex.Message, null, ("OK", null, true)); }
        }

        void SetPrepBar(double f)
        {
            f = Math.Max(0, Math.Min(1, f));
            PrepDone.Width = new GridLength(f, GridUnitType.Star);
            PrepLeft.Width = new GridLength(1 - f, GridUnitType.Star);
        }

        void PrepLine(string l)
        {
            var lm = PrepLibsRx.Match(l);
            if (lm.Success) { long.TryParse(lm.Groups[1].Value, out prepLibs); return; }
            if (!l.StartsWith("##prep ")) return;
            var v = new Dictionary<string, string>();
            foreach (System.Text.RegularExpressions.Match m in PrepField.Matches(l)) v[m.Groups[1].Value] = m.Groups[2].Success && m.Groups[2].Value != "" ? m.Groups[2].Value : m.Groups[3].Value;
            if (!v.TryGetValue("state", out var st) || st != "running") return;
            int pct = v.TryGetValue("pct", out var p) && int.TryParse(p, out var pi) ? pi : 0;
            long done = v.TryGetValue("done", out var d) && long.TryParse(d, out var di) ? di : 0;
            bool shaders = v.TryGetValue("phase", out var ph) && ph == "shaders";
            var now = DateTime.UtcNow;
            string eta = "estimating the time...";
            double bar = pct / 100.0;                                   // reading the game data: the game's own share (the first tenth)
            if (shaders)
            {
                double libTotal = prepLibs > 0 || (prepW0 >= 0 && (now - prepT0).TotalSeconds < 30) ? Math.Max(PrepLibs, prepLibs) : 0;      // no libraries on this card: none counted
                double total = libTotal / PrepLibRate + Math.Max(0, Math.Max(PrepJobs, done) - PrepJobsFree) / PrepJobRate;
                double w = Math.Min(libTotal, prepLibs) / PrepLibRate + Math.Max(0, done - PrepJobsFree) / PrepJobRate;
                if (prepW0 < 0) { prepW0 = w; prepT0 = now; }
                bar = 0.10 + 0.90 * Math.Min(1, w / total);
                double el = (now - prepT0).TotalSeconds, k = (el + 60) / (w - prepW0 + 60), raw = Math.Min(3 * 3600, k * Math.Max(0, total - w));
                if (prepEtaShown >= 0) prepEtaShown = Math.Max(0, prepEtaShown - (now - prepEtaAt).TotalSeconds);      // counts down by itself
                prepEtaAt = now;
                if (el >= 5) prepEtaShown = prepEtaShown < 0 ? raw : prepEtaShown + (raw - prepEtaShown) * (raw > prepEtaShown ? 0.04 : 0.08);
                if (prepEtaShown >= 0)
                {
                    int sec = (int)Math.Round(prepEtaShown), min = (int)Math.Round(sec / 60.0);
                    eta = sec < 45 ? "less than a minute left" : min <= 1 ? "about a minute left" : "about " + min + " minutes left";
                }
            }
            prepBar = Math.Max(prepBar, Math.Min(0.99, bar));            // never backwards
            PrepPct.Text = (int)(prepBar * 100) + "%";
            SetPrepBar(prepBar);
            PrepDetail.Text = shaders ? "Compiling the shaders" : "Reading the game data";
            PrepEta.Text = eta;
        }

        void PrepEnded(int code)
        {
            prep = null;
            PrepPanel.Visibility = Visibility.Collapsed; PlayButtons.Visibility = Visibility.Visible;
            if (!prepCancelled && code == 0) { Core.ShaderStamp = Core.ShaderKey(); SaveQuiet(); }      // before the check below reads it
            RunChecks();
            if (prepCancelled) { Status("Shader preparation stopped: it goes on from where it was next time", "warn"); return; }
            if (code == 0) { Status("Shaders prepared", "good"); if (prepThenPlay) Start(); return; }
            if (code == Core.PrepSilent)           // a hidden game that hangs never keeps the player from the match
            {
                Core.ShadersNotMade("failed");
                Status("The shader preparation did not answer: the shaders are made while you play", "warn");
                if (prepThenPlay) Start(); else Show("Shader preparation", "It stopped answering and was closed. You can play: the shaders are then made behind the menus.", null, ("OK", null, true));
                return;
            }
            if (code == 3) { if (prepThenPlay) Start(); else Show("Shaders", "This graphics card prepares its shaders while you play (no stage libraries): nothing to do here.", null, ("OK", null, true)); return; }
            var tail = Core.PrepareLogTail(8);
            string help = GlslangHelp(tail);
            if (help != null) { Show("Shader preparation failed", help, tail, ("OK", null, true)); return; }
            // (28/12) every shader is made before the game starts: a preparation that failed is tried once more (it goes on from where it was)
            // before the player is asked; only after the second failure the game may start without them
            if (code == 5 && prepStuck < 8) { Updater.Log("shader preparation: the graphics driver never came back from one pipeline, which is left out from now on; goes on"); StartPrep(prepThenPlay, prepAgain, prepStuck + 1); return; }
            if (!prepAgain) { Updater.Log("shader preparation failed: exit code " + code + ", tried again"); StartPrep(prepThenPlay, true); return; }
            Show("Shader preparation failed", "It failed twice. Exit code " + code + ". Last lines of build\\prepare.log:", tail,
                 ("Play anyway", () => Start(), false), ("OK", null, true));
        }

        /// <summary>(0.2.66) ssbu_glslang.dll (the shader translator) could not be loaded: what to do, in plain words, from the
        /// game's message (runtime/nvn_vk_draw.c vk_glslang_load); null for any other failure. 0.2.64 / 0.2.65 shipped a copy that
        /// needed the Visual C++ Redistributable. SSBU_GLSLANG_HELP=0: the plain "exit code" message as before.</summary>
        internal static string GlslangHelp(string[] tail)      // (os-protocol-v2: internal, OsPlay.cs)
        {
            if (Environment.GetEnvironmentVariable("SSBU_GLSLANG_HELP") == "0") return null;
            string l = tail?.LastOrDefault(x => x.Contains("ssbu_glslang.dll cannot be loaded"));
            if (l == null) return null;
            string head = "The game could not load ssbu_glslang.dll, the part that translates the game's shaders for your graphics card. ";
            if (l.IndexOf("MSVCP", StringComparison.OrdinalIgnoreCase) >= 0 || l.IndexOf("VCRUNTIME", StringComparison.OrdinalIgnoreCase) >= 0
                || l.IndexOf("build_glslang.bat", StringComparison.OrdinalIgnoreCase) >= 0)
                return head + "The copy of 0.2.64 / 0.2.65 needs the Microsoft Visual C++ Redistributable, which this PC does not have. Close and reopen "
                     + "the launcher to update SSBU Arena (0.2.66 and later do not need it), or install \"Microsoft Visual C++ 2015-2022 "
                     + "Redistributable (x64)\" from Microsoft's site, then try again.";
            if (l.Contains("itself"))
                return head + "The file is missing, maybe removed by an antivirus. Use \"Check and repair\" in Settings, then try again.";
            if (l.Contains("antivirus"))
                return head + "Windows or an antivirus blocks it. Allow the SSBU Arena folder in your antivirus, use \"Check and repair\" in Settings, then try again.";
            return head + "Use \"Check and repair\" in Settings, then try again. If it still fails, send us the lines below.";
        }

        void PrepCancel_Click(object sender, RoutedEventArgs e)
        {
            if (prep == null) return;
            prepCancelled = true;
            try { prep.Kill(); } catch { }
        }

        /// <summary>(0.2.8) the prepared shaders thrown away (build\cachek): the next PLAY prepares them again from nothing</summary>
        void DeleteShaders_Click(object sender, RoutedEventArgs e)
        {
            if (prep != null || game != null || Core.GameRunning()) { Show("Shaders", "Close the game and wait for the preparation to end first.", null, ("OK", null, true)); return; }
            Show("Delete the shaders?", "The prepared shaders of this PC are deleted. The next PLAY prepares them again (about 10 minutes). Do it when the game shows wrong pictures or stutters after a driver update.", null,
                 ("Delete", () =>
                 {
                     try { if (System.IO.Directory.Exists(Core.VkCache)) System.IO.Directory.Delete(Core.VkCache, true); }
                     catch (Exception ex) { Show("Shaders", "Some files could not be deleted: " + ex.Message, null, ("OK", null, true)); return; }
                     Core.ShaderStamp = ""; SaveQuiet();
                     RunChecks();
                     Status("Shaders deleted: PLAY prepares them again", "warn");
                 }, false),
                 ("Cancel", null, true));
        }

        void PrepareNow_Click(object sender, RoutedEventArgs e)
        {
            if (!SaveQuiet()) return;
            if (!Core.CanPrepare()) { Show("Shaders", "This build of the game cannot prepare its shaders outside the game yet: it prepares them itself at its first start.", null, ("OK", null, true)); return; }
            StartPrep(false);
        }

        /// <summary>(0.2.37) online: a fresh lobby ticket right before the game starts (the lobby refuses a game without one, and a new
        /// game only with a ticket made a short time ago), then the game; offline: the game</summary>
        void Start() => Start(false);

        void Start(bool saveTried)
        {
            // (make-save) no save yet: the game makes it first, hidden (Core.MakeSave, about a minute, once), then PLAY goes on
            // (one try per PLAY: when it fails the game makes its save itself at this start, as before 0.2.10)
            if (!saveTried && Core.NeedsMakeSave() && !Core.GameRunning())
            {
                if (makingSave) return;
                makingSave = true;
                makingSaveSince = System.Diagnostics.Stopwatch.StartNew();
                var tick = new System.Windows.Threading.DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
                tick.Tick += (s, e) => { if (makingSave) SetState(); else tick.Stop(); };
                tick.Start();
                SetState();
                Task.Run(() => Core.MakeSave(Core.Saves)).ContinueWith(t =>
                {
                    makingSave = false;
                    tick.Stop();
                    string r = t.IsFaulted ? "make save: " + t.Exception.GetBaseException().Message : t.Result;
                    if (r != "") Updater.Log(r);
                    SetState();
                    if (quitting) return;      // the launcher is closing (StopMakeSave)
                    if (t.IsFaulted) { Show("Could not prepare your save file", t.Exception.GetBaseException().Message, null, ("OK", null, true)); return; }
                    if (r.StartsWith(Core.MakeSaveFailed))
                    {
                        Updater.Log("PLAY: no save yet: the game makes its own at this start");
                        Status("Your save file could not be prepared in advance: the game creates it at this start (the first start takes longer)", "warn");
                    }
                    Start(true);
                }, TaskScheduler.FromCurrentSynchronizationContext());
                return;
            }
            Core.Ticket = null;
            if (!(Core.Online && Core.HasOnline)) { StartGame(); return; }
            PlayButton.IsEnabled = false;
            Status("Checking your account...", "busy");
            // (os-light) Arena's own session first; without it the online pass OpenSmash handed over (Handoff.cs)
            bool own = Account.SignedIn;
            Task.Run(() => { if (!own) return Handoff.Current(); string tk = Account.LobbyTicket(); Mastery.TryWrite(); return tk; }).ContinueWith(t =>      // (22/11) + the mastery points for the game (Mastery.cs: never throws)
            {
                PlayButton.IsEnabled = true;
                if (t.IsFaulted) Updater.Log("PLAY: online pass not received: " + LogReport.Mask(t.Exception.GetBaseException().Message));      // (0.2.89) for Send logs
                else Updater.Log("PLAY: online pass " + (string.IsNullOrEmpty(t.Result) ? "none (not signed in, nothing handed over)" : own ? "received from the Arena server" : "handed over by " + Handoff.From));
                if (t.IsFaulted) { SetState(); Show("Online", PcClock.With("Could not get your online pass: " + t.Exception.GetBaseException().Message), null, ("Play offline", () => { Core.Online = false; OnlineBox.IsChecked = false; SaveQuiet(); RefreshOnline(); StartGame(); }, false), ("OK", null, true)); return; }
                Core.Ticket = t.Result;
                SetState();
                StartGame();
            }, TaskScheduler.FromCurrentSynchronizationContext());
        }

        // (0.2.37) the online pass renewed while the game runs: a new ticket at half its life into Core.TicketFile, which the game reads
        // again (runtime/net_relay.c SSBU_ONLINE_TICKET_FILE) and sends to the lobby; a failed try again a minute later
        System.Windows.Threading.DispatcherTimer ticketTimer;
        void RenewTicketLater(TimeSpan after)
        {
            if (ticketTimer == null)
            {
                ticketTimer = new System.Windows.Threading.DispatcherTimer();
                ticketTimer.Tick += (s, e) =>
                {
                    ticketTimer.Stop();
                    if (game == null || Core.Ticket == null) return;
                    // (os-light) with a pass from OpenSmash: the newer one it sent through the pipe, if any (else again in a minute)
                    bool own = Account.SignedIn;
                    string have = Core.Ticket;
                    Task.Run(() => own ? Account.LobbyTicket() : Handoff.NewerThan(have) ?? throw new Exception("no newer pass from OpenSmash yet")).ContinueWith(t =>
                    {
                        if (game == null || Core.Ticket == null) return;
                        if (t.IsFaulted) { Updater.Log("online pass: renewal failed (" + t.Exception.GetBaseException().Message + "), again in a minute"); RenewTicketLater(TimeSpan.FromMinutes(1)); return; }
                        Core.Ticket = t.Result;
                        Core.WriteTicketFile(t.Result);
                        RenewTicketLater(Core.TicketRenewAfter(t.Result));
                    }, TaskScheduler.FromCurrentSynchronizationContext());
                };
            }
            ticketTimer.Stop();
            ticketTimer.Interval = after;
            ticketTimer.Start();
        }

        bool codeRepairAsked, codeRepairDone;
        /// <summary>(online-mm 15/11) GameCode.cs: a game DLL built from other sources than the exe's (13/11) is built again by the setup
        /// (asked once per launcher run; after a repair that did not help, only told). play: what PLAY does when the player keeps
        /// it as it is (null at the start). True = a dialog was shown (PLAY waits for it).</summary>
        bool CheckGameCode(Action play)
        {
            string why = GameCode.Mismatch();
            if (why == null) return false;
            Updater.Log("game code: " + why);
            if (codeRepairDone)
            {
                Show("Game files", "The game DLL still does not match this version after the repair (" + why + "). Use Settings > Game files > Run the setup again.",
                     null, ("OK", null, true));
                return false;
            }
            if (codeRepairAsked && play == null) return false;
            codeRepairAsked = true;
            var buttons = new List<(string, Action, bool)> { ("Repair", RepairGameCode, true) };
            if (play != null) buttons.Add(("Play as it is", play, false)); else buttons.Add(("Not now", null, false));
            Show("Repair the game", "The game DLL was not built from the files of this version (" + why + "). " +
                 "Online, games with other files are not paired, and a mixed game can desync. The setup builds it again (minutes, " +
                 "longer when much changed).", null, buttons.ToArray());
            return true;
        }

        void RepairGameCode()
        {
            setupPy = Installer.Python;
            if (setupPy == null || Core.GameRunning()) { Show("Repair", Core.GameRunning() ? "Close the game first." : "The setup's Python is missing: use Run the setup again.", null, ("OK", null, true)); return; }
            if (!GameCode.PrepareRepair(out var err)) { Show("Repair", "Could not prepare the repair: " + err, null, ("OK", null, true)); return; }
            Updater.Log("game code: repair: the game DLL removed, compile / link run again");
            codeRepairDone = true;
            choice = new SetupChoice { Location = Core.Build };
            SetupOverlay.Visibility = Visibility.Visible;
            RunSetup();
        }

        /// <summary>(online-mm 15/11) SSBU_ARENA_PASS_GUARD (default on): the launcher keeps the online pass of a running game alive (the X
        /// goes to the tray, quitting is asked, a launcher opened again takes the running game back). =0: as before</summary>
        static bool PassGuard => Environment.GetEnvironmentVariable("SSBU_ARENA_PASS_GUARD") != "0";

        /// <summary>(online-mm 15/11) a game started by an earlier launcher is still online (its pass file is there, it started before
        /// this launcher): this launcher follows it (its end, its crash report) and renews its pass at once, then as usual. The game
        /// reads the pass file again within 5 s and sends it to the lobby (runtime/net_relay.c); a game the lobby already dropped
        /// for an ended pass joins again with it.</summary>
        void AdoptRunningGame()
        {
            if (!PassGuard || game != null || !Account.SignedIn || !(Core.Online && Core.HasOnline) || !System.IO.File.Exists(Core.TicketFile)) return;
            Process p = null;
            var mine = Process.GetCurrentProcess().StartTime;
            foreach (var n in new[] { "ssbu_native", "ssbu_native_rb", "ssbu_ui_native" })
                foreach (var x in Process.GetProcessesByName(n))
                {
                    try { if (x.StartTime < mine && (p == null || x.StartTime < p.StartTime) && !Core.IsPadProbe(x)) p = x; } catch { }      // (fix/0281: not a page's controller probe)
                }
            if (p == null) return;
            try { p.EnableRaisingEvents = true; } catch (Exception e) { Updater.Log("online pass: the running game cannot be followed (" + e.Message + ")"); return; }
            game = p;
            gameStarted = p.StartTime.ToUniversalTime();
            game.Exited += (s, e) => Dispatcher.Invoke(GameExited);
            Updater.Log("online pass: a game started before this launcher is running (process " + p.Id + "): its pass is renewed from here");
            Core.Ticket = "";                      // (not null: the renewal's checks) the real one comes now
            RenewTicketLater(TimeSpan.FromSeconds(1));
            SetState();
            ToTray();
        }

        bool makingSave;      // (make-save) Core.MakeSave runs (Start)
        System.Diagnostics.Stopwatch makingSaveSince = new System.Diagnostics.Stopwatch();

        void StartGame()
        {
            bool first = Core.FirstRun();
            PadLiveStop();
            gameStarted = DateTime.UtcNow;
            try { game = Core.Launch(); }
            catch (Exception ex) { Show("Could not start the game", ex.Message, null, ("OK", null, true)); return; }
            game.Exited += (s, e) => Dispatcher.Invoke(GameExited);
            if (App.PlayRanked) App.PlayEvent(OsProtocol.Event("play", "state", "game_started", "online", Core.Ticket != null));      // (os-light)
            if (Core.Ticket != null) RenewTicketLater(Core.TicketRenewAfter(Core.Ticket));
            SetState();
            if (first) StatusText.Text = "First start: preparing the shaders";
            ToTray();
        }

        // ---------------------------------------------------------------- the notification area while the game runs
        System.Windows.Forms.NotifyIcon tray;
        bool quitting, trayToldOnce;

        /// <summary>while the game runs the launcher leaves the screen and the taskbar for the notification area (the hidden
        /// icons), as game launchers do; the icon's menu or a double click brings it back</summary>
        void ToTray()
        {
            if (tray == null)
            {
                tray = new System.Windows.Forms.NotifyIcon { Text = "SSBU Arena", Icon = System.Drawing.Icon.ExtractAssociatedIcon(Updater.ExePath) };
                var menu = new System.Windows.Forms.ContextMenuStrip();
                menu.Items.Add("Open SSBU Arena", null, (s, e) => Dispatcher.Invoke(FromTray));
                menu.Items.Add("Quit the launcher", null, (s, e) => Dispatcher.Invoke(() =>
                {
                    // (online-mm 15/11) the pass of an online game is renewed by the launcher only: quitting ends online play in ~35 min
                    if (PassGuard && game != null && Core.Ticket != null && MessageBox.Show("The game is online. SSBU Arena renews its online pass every 15 minutes: " +
                            "without the launcher the game leaves online play within about 35 minutes.\n\nQuit the launcher anyway?", "SSBU Arena",
                            MessageBoxButton.YesNo, MessageBoxImage.Warning, MessageBoxResult.No) != MessageBoxResult.Yes) return;
                    quitting = true; HideTray(); Application.Current.Shutdown();
                }));
                tray.ContextMenuStrip = menu;
                tray.DoubleClick += (s, e) => Dispatcher.Invoke(FromTray);
                Closed += (s, e) => HideTray();
            }
            tray.Visible = true;
            Hide();
        }

        /// <summary>back on the screen: from the icon, or a second launcher that was opened (App.xaml.cs)</summary>
        public void FromTray()
        {
            if (game == null) HideTray();      // the icon stays only while a game runs
            base.Show();
            if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal;
            Activate();
        }

        void HideTray() { if (tray != null) { tray.Visible = false; tray.Dispose(); tray = null; } }

        DateTime gameStarted;

        void GameExited()
        {
            // (fix/exit-report-0279) the game's exit code (cmd.exe of Core.Launch passes it on; an adopted game's own)
            int? exitCode = null;
            try { exitCode = game?.ExitCode; } catch { }
            game = null;
            if (App.PlayRanked) App.PlayEvent(OsProtocol.Event("play", "state", "game_exited", "exit_code", exitCode.HasValue ? (object)exitCode.Value : null));      // (os-light)
            ticketTimer?.Stop(); Core.Ticket = null; Core.DeleteTicketFile();      // (0.2.37) the pass leaves the PC with the game
            {   // (0.2.18) the game crashed: its report to the server (CrashReport.cs)
                var started = gameStarted;
                bool exitOn = CrashReport.ExitReportOn;
                if (exitOn) Updater.Log("game ended: exit code " + (exitCode.HasValue ? ExitCodes.Describe(exitCode.Value) : "unknown"));
                Task.Run(() =>
                {
                    bool sent = CrashReport.SendIfCrashed(started, out bool crashed);
                    // (fix/exit-report-0279, SSBU_ARENA_EXIT_REPORT) died without its crash handler (fast-fail, heap corruption, stack
                    // overflow, abort(), a driver): no crash file, so the exit code and the end of game.log are sent instead
                    if (ExitCodes.ShouldReport(exitCode, crashed, exitOn) && !CrashReport.ClosedByPlayer()) { crashed = true; sent = CrashReport.SendExitReport(started, exitCode.Value); }
                    try { CrashReport.SendDesync(started); } catch { }      // (29/12) the two games of a match came apart
                    try { CrashReport.SendNorb(started); } catch { }      // (0.2.89) a ranked match cancelled: the rollback connection could not start
                    return Tuple.Create(crashed, sent);
                }).ContinueWith(t =>
                {
                    if (t.Exception == null && t.Result.Item1) Status(t.Result.Item2 ? "The game crashed: a report was sent to help fix it" : "The game crashed", "warn");
                }, TaskScheduler.FromCurrentSynchronizationContext());
            }
            // (0.2.12) the in-game menu (F1) writes graphics.ini: its choices shown here, and kept by the next PLAY
            try { Core.LoadGfx(); bool was = loading; loading = true; FillSettings(); loading = was; } catch { }
            ReplaysAfterGame();         // (MainWindow.Replays.cs) the cap on local files, the upload of new online matches
            if (!App.PlayRanked) System.Threading.Tasks.Task.Run(() => RbTelemetry.SendPending());      // (rb-delay-telemetry) the matches' delay lines, one call
            RankedAfterGame();          // (0.2.53) the elo of the matches just played (MainWindow.Ranked.cs)
            HideTray();
            FromTray();
            SetState();
            {   // (0.2.66) the game stopped because ssbu_glslang.dll did not load: what to do, in plain words
                var tail = Core.LogTail(8);
                string help = GlslangHelp(tail);
                if (help != null) Show("The game could not start its graphics", help, tail, ("OK", null, true));
                // (fix/0290-install) 0xC0E90002: Windows' Smart App Control blocked the game in its loader (SmartAppControl.cs)
                else if (SmartAppControl.IsBlocked(exitCode))
                {
                    Updater.Log("game ended: blocked by Smart App Control / App Control (0xC0E90002; Smart App Control " + SmartAppControl.Describe(SmartAppControl.ReadState()) + ")");
                    Show("Windows blocked the game", SmartAppControl.BlockedHelp(exitCode), null, ("Open Windows Security", OpenWindowsSecurity, true), ("OK", null, false));
                }
            }
        }

        /// <summary>(fix/0290-install) Windows Security, where Smart App Control is turned off</summary>
        static void OpenWindowsSecurity()
        {
            try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("windowsdefender://appbrowser") { UseShellExecute = true }); }
            catch { try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("ms-settings:windowsdefender") { UseShellExecute = true }); } catch { } }
        }

        bool sacWarned;      // (fix/0290-install) the Smart App Control warning before the setup / PLAY: once per launcher start

        /// <summary>(fix/0290-install) Smart App Control on: said once before the setup or PLAY, with "Continue anyway" (go) and
        /// Windows Security. True when the warning is shown (go runs from its button).</summary>
        bool WarnSmartAppControl(bool setup, Action go)
        {
            if (sacWarned || !SmartAppControl.CheckOn) return false;
            int? state = SmartAppControl.ReadState();
            string text = SmartAppControl.WarnBefore(state, setup);
            if (text == null) return false;
            sacWarned = true;
            Updater.Log((setup ? "setup" : "play") + ": Smart App Control is on (VerifiedAndReputablePolicyState " + state + "): warned");
            Show("Smart App Control is on", text, null, ("Open Windows Security", OpenWindowsSecurity, true), ("Continue anyway", go, false));
            return true;
        }
    }
}
