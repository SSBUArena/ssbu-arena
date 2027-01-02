// SPDX-License-Identifier: GPL-3.0-or-later
// (os-protocol-v2) SSBU-Arena.exe --play [--ticket-stdin] [--offline] [--allow-original-menu]: Arena's PLAY without Arena's window,
// for OpenSmash Ultimate's Ranked card. The same steps as the window's Play_Click / Start / StartGame / GameExited, with the
// same functions of Core, SharedData, FileCheck, GameCode and CrashReport; MainWindow is not touched. Where the window shows a
// dialog that needs the player, --play ends with an "error" line that has a code (50-56, OsProtocol.cs) and the "action" that
// fixes it. Lines ("v":2) on stdout, also in <build>\logs\os_play.log (never a ticket):
//   start; progress (phase check | relink | shaders | ticket | launch); play game_started; info ticket_renewed;
//   play game_exited (exit_code, hint "graphics" + msg when the shader translator did not load); crash_report; done | error
// The account is the one of the pass OpenSmash hands over (Handoff.cs, --ticket-stdin): SSBU Arena's own session, if it has one,
// is not used here, so the player is always the one OpenSmash shows. The pipe also brings the mastery points and the avatar
// ({"cmd":"mastery"}, {"cmd":"avatar"}), read by OpenSmash with its own session; renewed tickets go to the running game as with
// the window (Core.TicketFile). SSBU Arena's window and --play exclude each other (the launcher's mutex); --play also holds
// Local\SSBUArena.Play for its whole run (--settings-set and --os-status tell it from the window by it).
// After the game: the crash files cleaned as for a report (CrashReport.Export), not sent (no session here): OpenSmash uploads
// them with its own session. The replays capped and re-coded small as after the window's games.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;

namespace Arena
{
    static class OsPlay
    {
        static string Ver => Updater.Current.ToString(3);

        sealed class Stop : Exception
        {
            public readonly OsCode Code; public readonly object[] Kv;
            public Stop(OsCode c, string msg, params object[] kv) : base(msg) { Code = c; Kv = kv; }
        }

        static OsOut o;
        static bool online, savedOnline;

        static void Progress(string phase, string title, object percent = null, object eta = null, string detail = null) =>
            o.Emit(OsProtocol.Event2("progress", "phase", phase, "title", title, "percent", percent, "eta_s", eta, "detail", detail));

        static void Info(string msg, params object[] kv)
        {
            var e = OsProtocol.Event2("info", "msg", msg);
            for (int i = 0; i + 1 < kv.Length; i += 2) e[(string)kv[i]] = kv[i + 1];
            o.Emit(e);
        }

        /// <summary>Core.Save with the online choice as launcher.ini holds it (--offline is for this start only)</summary>
        static void Save()
        {
            bool now = Core.Online;
            Core.Online = savedOnline;
            try { Core.Save(); } finally { Core.Online = now; }
        }

        public static int Run(OsArgs a)
        {
            o = new OsOut(null);
            Core.FromOpenSmash = true;
            try
            {
                if (a.Error != null) { o.Emit(OsProtocol.Error2(OsCode.BadArguments, a.Error)); return (int)OsCode.BadArguments; }
                o.Emit(OsProtocol.Event2("start", "op", "play", "arena", Ver, "pid", Process.GetCurrentProcess().Id));
                string wine = WineCheck.Version();
                if (wine != null) throw new Stop(OsCode.NotSupported, WineCheck.Message(wine));
                if (Core.Repo == null || !File.Exists(Core.Exe))
                    throw new Stop(OsCode.NotInstalled, "SSBU Arena is not installed beside this SSBU-Arena.exe (or its game is not built yet): run --setup-from-opensmash first");
                try { o.Log = Installer.OpenLog(Path.Combine(Core.Build, @"logs\os_play.log")); } catch { }
                if (a.TicketStdin) Handoff.FromStdin(a.Offline ? TimeSpan.Zero : TimeSpan.FromSeconds(10));
                Handoff.FromEnvironment();
                Updater.Log("play (OpenSmash): started; online pass handed over: " + (Handoff.Active ? Handoff.From : "none") + (a.Offline ? "; offline" : ""));
                using (var play = new Mutex(false, OsLocks.Play))
                using (var launcher = new Mutex(false, OsLocks.Launcher))
                {
                    bool mine = false, hold = false;
                    try
                    {
                        // (fix/0281) the Play mutex first: it is created just above, so OsLocks.Exists(Play) was always true and every
                        // busy said "already being played from another --play" (also with only the launcher's window open)
                        try { mine = play.WaitOne(0); } catch (AbandonedMutexException) { mine = true; }
                        if (!mine) throw new Stop(OsCode.Busy, OsLocks.BusyText(true, false, false));
                        try { hold = launcher.WaitOne(0); } catch (AbandonedMutexException) { hold = true; }
                        if (!hold) throw new Stop(OsCode.Busy, OsLocks.BusyText(false, OsLocks.Exists(OsLocks.Setup), OsLocks.Exists(OsLocks.Page)));
                        // (fix/0281) a page of the window (--page ... --opensmash) holds no launcher mutex: 3 busy, as for the window, before the
                        // game check (its controllers' live test was taken for a running game: 4 game_running)
                        if (OsLocks.Exists(OsLocks.Page)) throw new Stop(OsCode.Busy, OsLocks.BusyText(false, false, true));
                        return Play(a);
                    }
                    finally
                    {
                        if (mine) try { play.ReleaseMutex(); } catch { }
                        if (hold) try { launcher.ReleaseMutex(); } catch { }
                    }
                }
            }
            catch (Stop s)
            {
                o.Emit(OsProtocol.Error2(s.Code, s.Message, s.Kv));
                try { Updater.Log("play (OpenSmash): " + OsProtocol.Name(s.Code) + ": " + s.Message); } catch { }
                return (int)s.Code;
            }
            catch (Exception e)
            {
                o.Emit(OsProtocol.Error2(OsCode.Internal, e.GetType().Name + ": " + e.Message));
                try { Updater.Log("play (OpenSmash): internal error: " + e); } catch { }
                return (int)OsCode.Internal;
            }
            finally { try { o.Log?.Dispose(); } catch { } }
        }

        static int Play(OsArgs a)
        {
            var sw = Stopwatch.StartNew();
            Core.Load();
            savedOnline = Core.Online;
            online = !a.Offline;
            if (online && !Core.HasOnline) throw new Stop(OsCode.OnlineSettings, "This build of the game has no online play: run --setup-from-opensmash to update it");
            if (online && !Core.Online) { savedOnline = Core.Online = true; Updater.Log("play (OpenSmash): online was off: turned on (kept, as the window's --play-ranked does)"); }

            // a game of this install already runs: followed when it is online with a pass file (a --play that ended early), else refused
            var running = RunningGame(out bool here);
            if (running != null)
            {
                if (here && online && File.Exists(Core.TicketFile) && Handoff.Active) return Adopt(running, sw);
                running.Dispose();
                throw new Stop(OsCode.GameRunning, "The game is already running: close it first");
            }

            // the launcher is new, the game is not: the lobby refuses it (2618-0201 in Ranked). OpenSmash's action "setup" ends the update
            string behind = online ? Updater.GameBehind() : null;
            if (behind != null)
            {
                Updater.Log("play (OpenSmash): " + behind);
                throw new Stop(OsCode.UpdateNeeded, "SSBU Arena needs its update before you can play online (" + behind + "): press Update");
            }

            // 60 FPS benchmark gate for online play (offline stays unblocked)
            if (online && BenchPass.GateEnabled)
            {
                var gate = Bench.CheckPass();
                if (!gate.Ok)
                {
                    Updater.Log("play (OpenSmash): benchmark gate blocked (" + gate.Code + "): " + gate.Reason);
                    throw new Stop(OsCode.BenchmarkRequired, gate.Reason, "bench_code", gate.Code);
                }
            }

            // the shared game data linked again when OpenSmash changed its files (MainWindow.SharedEnsure)
            if (SharedData.InUse)
            {
                string bad = SharedData.Problem();
                if (bad != null)
                {
                    Progress("relink", "Linking OpenSmash Ultimate's game files again");
                    Updater.Log("play (OpenSmash): shared data: " + bad + ": linking again");
                    var r = SharedData.Relink(SharedData.FindOpenSmash());
                    string still = r.Item1 ? SharedData.Problem() : r.Item2;
                    // (fix/uninstall-0281) damaged game data (shared_gamedata.py Damaged): 15 opensmash_data_damaged with its details, action
                    // "opensmash_files" (a new dump in OpenSmash or the player's own files), not 55 "setup" (the setup only finds the same)
                    var dmg = SharedData.LastDamage;
                    if (OsRules.PlayRelinkCode(r.Item1, still, dmg != null) == OsCode.OpenSmashDataDamaged)
                        throw new Stop(OsCode.OpenSmashDataDamaged, still ?? "OpenSmash Ultimate's game data is damaged", OsProtocol.DamagedFields(dmg));
                    if (still != null) throw new Stop(OsCode.SharedData, "OpenSmash Ultimate's game files cannot be used: " + still);
                    Info("OpenSmash Ultimate had changed its game files: linked to them again (" + r.Item2 + ")");
                }
            }

            // the online settings (MainWindow "Online settings")
            if (online)
            {
                if (!Handoff.Active)
                    throw new Stop(OsCode.NoPass, PcClock.With(a.TicketStdin || Handoff.From != "none" ? "The online pass handed over is missing, expired or not a lobby ticket: get a fresh one, then start again"
                                                                                          : "No online pass: pass a fresh lobby ticket with --ticket-stdin (or play --offline)"));      // (0.2.93) + a wrong clock
                var bad = Core.CheckOnline();
                if (bad.Count > 0) throw new Stop(OsCode.OnlineSettings, string.Join("; ", bad));
                AccountCheck();
            }
            try { Save(); }
            catch (Exception e) { throw new Stop(OsCode.Internal, "the settings could not be written: " + e.GetBaseException().Message); }

            // the game files, the Arena menu, the codecs, the game code (MainWindow.RunChecks / Play_Click / CheckGameCode)
            Progress("check", "Checking the game files");
            var checks = Core.CheckFiles(out var codecs);
            var badFiles = checks.Where(c => !c.Ok).ToList();
            if (badFiles.Any(c => c.Text == Core.ArenaMenuMissingText) && !Core.Competitive) throw new Stop(OsCode.ArenaMenu, Core.CompetitiveMissingText);      // (--allow-original-menu too)
            if (badFiles.Count == 1 && badFiles[0].Text == Core.ArenaMenuMissingText)
            {
                if (!a.AllowOriginalMenu)
                    throw new Stop(OsCode.ArenaMenu, "The Arena menu files are missing, so the game would start with the original Smash menu (" + Core.ArenaMenuOffReason() + "; build\\logs\\arena_menu.log). Check and repair makes them again.");
                Info("the Arena menu is missing: the game starts with the original menu (--allow-original-menu)");
            }
            else if (badFiles.Count > 0)
            {
                bool onlyCodecs = badFiles.Count == codecs.Count && codecs.Count > 0;
                if (onlyCodecs) throw new Stop(OsCode.Codecs, "The opening movie needs these Microsoft Store packages; without them the game starts on a black screen: " + string.Join(", ", codecs.Select(c => c.Split('|')[1])),
                                               "missing", codecs.Select(c => c.Split('|')[1]).ToList());
                throw new Stop(OsCode.GameFiles, "The game is not ready: " + string.Join("; ", badFiles.Select(c => c.Text)), "problems", badFiles.Select(c => c.Text).ToList());
            }
            string why = GameCode.Mismatch();
            if (why != null)
            {
                Updater.Log("game code: " + why);
                throw new Stop(OsCode.GameCode, "The game DLL was not built from the files of this version (" + why + "): online, games with other files are not paired. Repair builds it again (minutes).");
            }

            // the shaders first, with progress (MainWindow.StartPrep): the game then starts without the long wait
            // (OpenSmash has them prepared before it offers Play; here only when the driver changed since)
            if (Core.ShadersState() == "needed") Prepare();

            // (make-save) no save yet: the game makes it first, hidden (MainWindow.Start); a failure is logged and the game makes it at its start
            if (Core.NeedsMakeSave())
            {
                Progress("launch", Core.MakeSaveText, null, null, "first start only, about a minute");
                string made;
                try { made = Core.MakeSave(Core.Saves); }
                catch (Exception e)
                {
                    Updater.Log("make save: " + e.GetBaseException().Message);
                    throw new Stop(OsCode.LaunchFailed, e.GetBaseException().Message);      // the save folder cannot be written: the game could not keep a save either
                }
                if (made != "") Updater.Log(made);
                if (made.StartsWith(Core.MakeSaveFailed)) Progress("launch", "Your save file could not be prepared in advance: the game creates it at this start (the first start takes longer)");
            }

            // the online pass, the mastery points and the avatar from OpenSmash (MainWindow.Start)
            Core.Ticket = null;
            if (online)
            {
                Progress("ticket", "Getting your online pass");
                try { Core.Ticket = Handoff.Current(); }
                catch (Exception e) { throw new Stop(OsCode.NoPass, e.Message); }
                WriteMastery();
            }
            Core.LaunchAvatar = Handoff.Avatar;
            if (Core.LaunchAvatar != null && !File.Exists(Path.Combine(Core.AvatarsDir, "icons.txt")))
            {
                Progress("ticket", "Preparing the profile icons", null, null, "once, from your game files");
                Core.MakeAvatars();
            }

            // the game (MainWindow.StartGame)
            Progress("launch", "Starting SSBU Arena");
            Core.MakeLoadingArt();
            Core.Online = online;
            DateTime started = DateTime.UtcNow;
            Process game;
            try { game = Core.Launch(); }
            catch (Exception e) { throw new Stop(OsCode.LaunchFailed, "The game could not start: " + e.Message); }
            Updater.Log("play (OpenSmash): game started (" + (online ? "online, " + Regions.Text : "offline") + ")");
            o.Emit(OsProtocol.Event2("play", "state", "game_started", "online", online, "pid", SafePid(game)));
            return WaitGame(game, started, sw);
        }

        static int SafePid(Process p) { try { return p.Id; } catch { return 0; } }

        /// <summary>(os-protocol-v2) the console account id of the last online start (account.txt) against the pass's account: another
        /// account plays now (the one OpenSmash shows); said, not refused</summary>
        static void AccountCheck()
        {
            try
            {
                string f = Path.Combine(Core.Cfg, "account.txt");
                string have = File.Exists(f) ? File.ReadAllText(f).Trim() : null, want = Core.UidFromName("arena:" + Handoff.Uid);
                if (have != null && have.Length == 32 && have != want)
                {
                    Updater.Log("play (OpenSmash): the online pass is of another account than the last online start here: that account plays now");
                    Info("the online pass is of another account than the last online start of this install: the game plays as the pass's account", "account_changed", true);
                }
            }
            catch { }
        }

        /// <summary>the mastery points OpenSmash sent, in build\cache\mastery.txt (Mastery.cs's format); none sent: no file (the game
        /// shows "-" until a match tells it, as when the window could not read them)</summary>
        static void WriteMastery()
        {
            try { File.Delete(Mastery.File); } catch { }
            var lines = Handoff.MasteryLines;
            if (lines == null || Environment.GetEnvironmentVariable("SSBU_MASTERY_LAUNCHER") == "0") return;
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(Mastery.File));
                var sb = new StringBuilder("# my_opensmash_mastery (from OpenSmash Ultimate's launcher, " + DateTime.UtcNow.ToString("u") + "): fighter key, total\n");
                foreach (var l in lines) sb.Append(l).Append('\n');
                File.WriteAllText(Mastery.File + ".part", sb.ToString(), new UTF8Encoding(false));
                File.Move(Mastery.File + ".part", Mastery.File);
                Updater.Log("mastery: " + lines.Count + " line(s) from OpenSmash for the game");
            }
            catch (Exception e) { Updater.Log("mastery: not written (" + e.GetBaseException().Message + ")"); }
        }

        /// <summary>a game of any install running (Core.GameRunning's rule, as the window's "Already running"); here: of this install</summary>
        static Process RunningGame(out bool here)
        {
            here = false;
            Process found = null;
            foreach (var n in Core.GameNames)
                foreach (var p in Process.GetProcessesByName(n))
                {
                    if (Core.IsPadProbe(p)) { p.Dispose(); continue; }      // (fix/0281) a page's controllers' test is not a game
                    bool mine = false;
                    try { mine = p.MainModule.FileName.StartsWith(Core.Work + "\\", StringComparison.OrdinalIgnoreCase); } catch { }
                    if (found == null || (mine && !here)) { found?.Dispose(); found = p; here = mine; }
                    else p.Dispose();
                }
            return found;
        }

        /// <summary>(MainWindow.AdoptRunningGame) a game of this install started by an earlier --play or window is online: followed
        /// to its end, its pass renewed from the pipe at once</summary>
        static int Adopt(Process p, Stopwatch sw)
        {
            DateTime started;
            try { started = p.StartTime.ToUniversalTime(); } catch { started = DateTime.UtcNow; }
            Core.Ticket = Handoff.Current();
            Core.WriteTicketFile(Core.Ticket);
            Updater.Log("play (OpenSmash): a game of this install was already running (process " + SafePid(p) + "): followed, its pass renewed from the pipe");
            o.Emit(OsProtocol.Event2("play", "state", "game_started", "online", true, "pid", SafePid(p), "adopted", true));
            return WaitGame(p, started, sw);
        }

        /// <summary>the game runs: a newer ticket from the pipe goes to it at once (the file it reads again within 5 s); then its end</summary>
        static int WaitGame(Process game, DateTime started, Stopwatch sw)
        {
            string have = Core.Ticket;
            bool warned = false;
            while (!game.WaitForExit(2000))
            {
                if (!online || string.IsNullOrEmpty(have)) continue;
                string nt = Handoff.NewerThan(have);
                if (nt != null && Core.WriteTicketFile(nt))
                {
                    have = Core.Ticket = nt;
                    var ti = TicketInfo.Parse(nt, out _);
                    Updater.Log("play (OpenSmash): online pass renewed from the pipe");
                    Info("online pass renewed", "renewed", true, "expires", ti?.Expiry);
                    warned = false;
                }
                else if (!warned && TicketInfo.Parse(have, out _) is TicketInfo cur && cur.Expiry - DateTimeOffset.UtcNow.ToUnixTimeSeconds() < 600)
                {
                    warned = true;
                    Updater.Log("play (OpenSmash): the online pass expires within 10 minutes and no newer one came through the pipe");
                    Info("the online pass expires within 10 minutes: write a renewed ticket on the pipe", "expiring", true);
                }
            }
            int? exitCode = null;
            try { exitCode = game.ExitCode; } catch { }
            Core.DeleteTicketFile();
            Updater.Log("play (OpenSmash): game ended: exit code " + (exitCode.HasValue ? ExitCodes.Describe(exitCode.Value) : "unknown"));
            var exited = OsProtocol.Event2("play", "state", "game_exited", "exit_code", exitCode.HasValue ? (object)exitCode.Value : null);
            string help = MainWindow.GlslangHelp(Core.LogTail(8));
            if (help != null) { exited["hint"] = "graphics"; exited["msg"] = help; }
            else if (SmartAppControl.IsBlocked(exitCode))      // (fix/0290-install) Windows' Smart App Control blocked the game (SmartAppControl.cs)
            {
                exited["hint"] = "smart_app_control"; exited["msg"] = SmartAppControl.BlockedHelp(exitCode);
                Updater.Log("play (OpenSmash): blocked by Smart App Control / App Control (0xC0E90002; Smart App Control " + SmartAppControl.Describe(SmartAppControl.ReadState()) + ")");
            }
            o.Emit(exited);

            // the crash report, ready for OpenSmash's upload (CrashReport.cs); crash_reports read again (OpenSmash may have changed it meanwhile)
            try
            {
                var L = Core.ReadIni(Path.Combine(Core.Cfg, "launcher.ini"));
                Core.CrashReports = !(L.TryGetValue("crash_reports", out var cr) && cr == "off");
                var rep = CrashReport.Export(started, exitCode, Environment.GetEnvironmentVariable("SSBU_ARENA_CRASH_TEST") == "1");
                if (rep != null) { var e = OsProtocol.Event2("crash_report"); foreach (var kv in rep) e[kv.Key] = kv.Value; o.Emit(e); }
            }
            catch (Exception e) { Updater.Log("crash report: not prepared (" + e.GetBaseException().Message + ")"); }
            try   // (0.2.89) a ranked match cancelled (rollback did not start): no Arena session here to send it with; the log says so (Send logs)
            {
                var norb = new DirectoryInfo(Core.Work).GetFiles("*_norb.txt").Where(f => f.LastWriteTimeUtc > started).ToList();
                if (norb.Count > 0) Updater.Log("norb report: a ranked match was cancelled in this run (the rollback connection could not start; " + norb[0].Name + "); not sent from an OpenSmash play");
            }
            catch { }
            Core.Ticket = null;
            // the replays (MainWindow.ReplaysAfterGame): the cap on local files, the new ones re-coded small
            try { ReplayLibrary.Cap(); ReplayCompact.CompactFolder(ReplayLibrary.Folder); } catch (Exception e) { Updater.Log("replays after the game: " + e.GetBaseException().Message); }
            o.Emit(OsProtocol.Event2("done", "ok", true, "code", 0, "result", "played", "exit_code", exitCode.HasValue ? (object)exitCode.Value : null, "secs", Math.Round(sw.Elapsed.TotalSeconds)));
            return 0;
        }

        // ------------------------------------------------------------ the shader preparation
        /// <summary>Core.StartPrepare with progress lines; ends when the preparation ends. A failure the player must act on (the shader
        /// translator did not load) stops with launch_failed; any other one is tried once more, then the game prepares them itself.</summary>
        internal static void Prepare(OsOut outp = null, bool stopOnFail = true, bool again = false, int stuck = 0)
        {
            var oo = outp ?? o;
            var est = new PrepEstimate();
            DateTime last = DateTime.MinValue;
            oo.Emit(OsProtocol.Event2("progress", "phase", "shaders", "title", "Preparing the shaders", "percent", 0, "eta_s", null, "detail", null));
            int code = -1;
            // (a preparation that failed is tried once more: it goes on from where it was)
            for (int tries = 0; tries < 2 && code != 0 && code != 3 && code != Core.PrepSilent; tries++)
            using (var ended = new ManualResetEventSlim(false))
            {
                if (tries > 0) Updater.Log("shader preparation failed (OpenSmash): exit code " + code + ", tried again");
                Process p;
                try
                {
                    p = Core.StartPrepare(l =>
                    {
                        lock (est)      // (stdout and stderr both come here)
                        {
                            if (!est.Line(l)) return;
                            if ((DateTime.UtcNow - last).TotalSeconds < 2) return;
                            last = DateTime.UtcNow;
                            oo.Emit(OsProtocol.Event2("progress", "phase", "shaders", "title", est.Shaders ? "Compiling the shaders" : "Reading the game data",
                                                      "percent", Math.Round(est.Bar * 100, 1), "eta_s", est.EtaS, "detail", est.Detail));
                        }
                    }, c => { code = c; ended.Set(); });
                }
                catch (Exception e) { if (stopOnFail) throw new Stop(OsCode.LaunchFailed, "The shaders could not be prepared: " + e.Message); throw; }
                ended.Wait();
                p.Dispose();
            }
            if (code == 0) { Core.ShaderStamp = Core.ShaderKey(); if (outp == null) Save(); else { Core.NoAccountFile = true; Core.Save(); } Updater.Log("shaders prepared (OpenSmash)"); return; }
            Core.ShadersNotMade(code == 3 ? "not_supported" : "failed");
            if (code == 3) { oo.Emit(OsProtocol.Event2("info", "msg", "this graphics card prepares its shaders while playing (no stage libraries): nothing to do here")); return; }
            if (code == Core.PrepSilent)           // a hidden game that hangs never keeps the player from the match
            {
                if (!stopOnFail) throw new InvalidOperationException("The shader preparation did not answer any more and was closed: the shaders are made while playing");
                oo.Emit(OsProtocol.Event2("info", "msg", "the shader preparation did not answer any more and was closed: the shaders are made while playing", "prepare_exit_code", code));
                return;
            }
            var tail = Core.PrepareLogTail(8);
            string help = MainWindow.GlslangHelp(tail);
            Updater.Log("shader preparation failed (OpenSmash): exit code " + code);
            if (help != null)
            {
                if (stopOnFail) throw new Stop(OsCode.LaunchFailed, help, "hint", "graphics", "action", "repair-files");
                throw new InvalidOperationException(help);
            }
            if (code == 5 && stuck < 8) { Prepare(outp, stopOnFail, again, stuck + 1); return; }      // the driver never came back from one pipeline: left out from now on
            if (!again) { Prepare(outp, stopOnFail, true); return; }      // (28/12) it goes on from where it was
            if (!stopOnFail) throw new InvalidOperationException("The shader preparation failed twice (exit code " + code + "); last lines of build\\prepare.log: " + string.Join(" | ", tail));
            oo.Emit(OsProtocol.Event2("info", "msg", "the shader preparation failed twice (exit code " + code + "): the game prepares them itself at its start", "prepare_exit_code", code));
        }

        /// <summary>(MainWindow.PrepLine, without the window) the bar and the time left of a shader preparation from the game's
        /// "##prep" lines and its stage-library count: the same weights as the window (measured on the owner's PC)</summary>
        sealed class PrepEstimate
        {
            const double PrepLibs = 8602, PrepJobs = 42382, PrepJobsFree = 2300, PrepLibRate = 64, PrepJobRate = 85;
            static readonly Regex LibsRx = new Regex(@"nvn_vk_prep: progress: .*stage libraries (\d+)");
            static readonly Regex Field = new Regex("\"(\\w+)\":(?:\"([^\"]*)\"|(-?\\d+))");
            long libs; double w0 = -1, etaShown = -1; DateTime t0, etaAt;
            public double Bar; public bool Shaders; public object EtaS; public string Detail;

            /// <summary>true when the bar may have moved</summary>
            public bool Line(string l)
            {
                var lm = LibsRx.Match(l);
                if (lm.Success) { long.TryParse(lm.Groups[1].Value, out libs); return false; }
                if (!l.StartsWith("##prep ")) return false;
                var v = new Dictionary<string, string>();
                foreach (Match m in Field.Matches(l)) v[m.Groups[1].Value] = m.Groups[2].Success && m.Groups[2].Value != "" ? m.Groups[2].Value : m.Groups[3].Value;
                if (!v.TryGetValue("state", out var st) || st != "running") return false;
                int pct = v.TryGetValue("pct", out var ps) && int.TryParse(ps, out var pi) ? pi : 0;
                long done = v.TryGetValue("done", out var ds) && long.TryParse(ds, out var di) ? di : 0;
                Shaders = v.TryGetValue("phase", out var ph) && ph == "shaders";
                var now = DateTime.UtcNow;
                double bar = pct / 100.0;
                EtaS = null;
                if (Shaders)
                {
                    double libTotal = libs > 0 || (w0 >= 0 && (now - t0).TotalSeconds < 30) ? Math.Max(PrepLibs, libs) : 0;
                    double total = libTotal / PrepLibRate + Math.Max(0, Math.Max(PrepJobs, done) - PrepJobsFree) / PrepJobRate;
                    double w = Math.Min(libTotal, libs) / PrepLibRate + Math.Max(0, done - PrepJobsFree) / PrepJobRate;
                    if (w0 < 0) { w0 = w; t0 = now; }
                    bar = 0.10 + 0.90 * Math.Min(1, w / total);
                    double el = (now - t0).TotalSeconds, k = (el + 60) / (w - w0 + 60), raw = Math.Min(3 * 3600, k * Math.Max(0, total - w));
                    if (etaShown >= 0) etaShown = Math.Max(0, etaShown - (now - etaAt).TotalSeconds);
                    etaAt = now;
                    if (el >= 5) etaShown = etaShown < 0 ? raw : etaShown + (raw - etaShown) * (raw > etaShown ? 0.04 : 0.08);
                    if (etaShown >= 0) EtaS = Math.Round(etaShown);
                    Detail = done.ToString(CultureInfo.InvariantCulture) + " shaders";
                }
                else Detail = null;
                Bar = Math.Max(Bar, Math.Min(0.99, bar));
                return true;
            }
        }
    }
    /// <summary>(fix/0281) OpenSmash's pipes stay with this process. .NET starts every process with handle inheritance on, and a v2
    /// command starts with OpenSmash's pipes inheritable (its standard handles, plus an inheritable copy of the standard output it
    /// starts with), so the game (through its cmd.exe), install.py and the compilers held them: when --play ended early (OpenSmash
    /// stopped it, or it failed) OpenSmash's reader saw no end of the lines until the game was closed (seen 03/12 on a test
    /// install), and its ticket lines still "went through" to a pipe nobody read.
    /// KeepHere, first thing of the command: each standard handle that is a pipe or a file is kept for this process only (a
    /// private copy: Console.Out / Console.Error write to it, Handoff reads Input), every inheritable handle is made not
    /// inheritable, and the standard handles become NUL (inheritable): a process started without its own pipes gets NUL, never
    /// an invalid handle (install.py's Python needs a valid standard input for its own children). A console (a developer's
    /// terminal) is left as it is. SSBU_ARENA_STD_INHERIT=1: as 0.2.80.</summary>
    static class OsStd
    {
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern IntPtr GetStdHandle(int n);
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern bool SetStdHandle(int n, IntPtr h);
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern uint GetFileType(IntPtr h);
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern bool GetHandleInformation(IntPtr h, out uint flags);
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern bool SetHandleInformation(IntPtr h, uint mask, uint flags);
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
        [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern bool DuplicateHandle(IntPtr sp, IntPtr sh, IntPtr tp, out IntPtr th, uint access, bool inherit, uint options);
        [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
        static extern IntPtr CreateFileW(string name, uint access, uint share, ref Sa sa, uint disposition, uint flags, IntPtr template);
        [System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
        struct Sa { public int Length; public IntPtr Descriptor; public bool Inherit; }

        const uint HandleFlagInherit = 1, DuplicateSameAccess = 2, GenericRead = 0x80000000, GenericWrite = 0x40000000, OpenExisting = 3;
        static readonly int[] Std = { -10, -11, -12 };      // STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE
        static bool done;

        /// <summary>this process's own standard input after KeepHere (null: Console.OpenStandardInput as before)</summary>
        public static Stream Input;

        public static int KeepHere()
        {
            if (done || Environment.GetEnvironmentVariable("SSBU_ARENA_STD_INHERIT") == "1") return 0;
            done = true;
            var me = GetCurrentProcess();
            var mine = new IntPtr[3];
            var keep = new HashSet<long>();
            for (int i = 0; i < 3; i++)
            {
                IntPtr h = GetStdHandle(Std[i]);
                if (h == IntPtr.Zero || h == new IntPtr(-1)) continue;
                uint t = GetFileType(h);
                if (t != 1 && t != 3) { keep.Add(h.ToInt64()); continue; }      // a console (2) or unknown: left as it is
                if (!DuplicateHandle(me, h, me, out mine[i], 0, false, DuplicateSameAccess)) { mine[i] = IntPtr.Zero; keep.Add(h.ToInt64()); }
            }
            int n = 0;
            for (long v = 4; v < 0x40000; v += 4)
            {
                if (keep.Contains(v)) continue;
                var h = new IntPtr(v);
                if (GetHandleInformation(h, out uint f) && (f & HandleFlagInherit) != 0 && SetHandleInformation(h, HandleFlagInherit, 0)) n++;
            }
            for (int i = 0; i < 3; i++)
            {
                if (mine[i] == IntPtr.Zero) continue;
                var sa = new Sa { Length = System.Runtime.InteropServices.Marshal.SizeOf(typeof(Sa)), Inherit = true };
                IntPtr nul = CreateFileW("NUL", i == 0 ? GenericRead : GenericWrite, 3, ref sa, OpenExisting, 0, IntPtr.Zero);
                if (nul != new IntPtr(-1)) SetStdHandle(Std[i], nul);
                var own = new Microsoft.Win32.SafeHandles.SafeFileHandle(mine[i], true);
                if (i == 0) Input = new FileStream(own, FileAccess.Read, 1);
                else
                {
                    var w = new StreamWriter(new FileStream(own, FileAccess.Write, 1), new UTF8Encoding(false)) { AutoFlush = true };
                    if (i == 1) Console.SetOut(w); else Console.SetError(w);
                }
            }
            return n;
        }
    }
}
