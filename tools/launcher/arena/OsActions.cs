// SPDX-License-Identifier: GPL-3.0-or-later
// (os-protocol-v2) SSBU-Arena.exe --action <name> [--full] and --uninstall [--keep-saves] [--dry-run]: the buttons of Arena's
// Settings > Game files without the window, for OpenSmash Ultimate's "SSBU Arena" settings. Each one does what the window's
// button does, with the same functions (FileCheck, scripts\verify.py, scripts\install.py, GameCode, Core); lines with "v":2:
// start, progress, info, then done (ok, result) or error (code, action), the same exit codes as the setup (OsProtocol.cs).
//   repair-files     FileCheck.Check (sizes; --full: the contents too), then verify.py repair + install.py remake what is missing
//                    or changed (MainWindow.FileCheck_Click / StartRepair). No list yet: it is made from the files as they are.
//   repair-code      the game DLL built again (GameCode.PrepareRepair + install.py), when it does not match this version (--full:
//                    also when it does)
//   prepare-shaders  the shader preparation of PLAY, now (Core.StartPrepare)
//   delete-shaders   the prepared shaders deleted (build\cache\vk): the next PLAY prepares them again
//   make-stages      the stage backgrounds made from the game files (Core.MakeStages, about 240 MB)
//   install-codecs   the opening movie's Microsoft Store packages (winget)
//   --uninstall      SSBU Arena's install folder removed (and its build folder when it is elsewhere), never anything of
//                    OpenSmash Ultimate (its folder is refused, links into it are removed as links, never followed);
//                    --keep-saves keeps the saves folder (the replays are in it); --dry-run only says what it would remove.
//                    (fix/uninstall-0281) only what is SSBU Arena's: a folder that holds anything else (an install made right in
//                    Downloads, D:\Games beside other games, a build folder chosen among other files) keeps the rest and itself
// Every one needs SSBU Arena's window closed and, except install-codecs, its game closed.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace Arena
{
    static class OsActions
    {
        static string Ver => Updater.Current.ToString(3);

        sealed class Stop : Exception
        {
            public readonly OsCode Code; public readonly object[] Kv;
            public Stop(OsCode c, string msg, params object[] kv) : base(msg) { Code = c; Kv = kv; }
        }

        static OsOut o;

        static void Progress(string phase, string title, object percent = null, string detail = null, object eta = null) =>
            o.Emit(OsProtocol.Event2("progress", "phase", phase, "title", title, "percent", percent, "eta_s", eta, "detail", detail));
        static void Info(string msg, params object[] kv)
        {
            var e = OsProtocol.Event2("info", "msg", msg);
            for (int i = 0; i + 1 < kv.Length; i += 2) e[(string)kv[i]] = kv[i + 1];
            o.Emit(e);
        }
        static int Done(string result, params object[] kv)
        {
            var e = OsProtocol.Event2("done", "ok", true, "code", 0, "result", result);
            for (int i = 0; i + 1 < kv.Length; i += 2) e[(string)kv[i]] = kv[i + 1];
            o.Emit(e);
            return 0;
        }

        public static int Run(OsArgs a)
        {
            o = new OsOut(a.StatusFile);
            Core.FromOpenSmash = true;
            string op = a.Mode == OsMode.Uninstall ? "uninstall" : a.ActionName;
            try
            {
                if (a.Error != null) throw new Stop(OsCode.BadArguments, a.Error);
                o.Emit(OsProtocol.Event2("start", "op", op, "arena", Ver, "pid", Process.GetCurrentProcess().Id));
                if (Core.Repo == null || (a.Mode != OsMode.Uninstall && !File.Exists(Core.Exe)))
                    throw new Stop(OsCode.NotInstalled, "SSBU Arena is not installed beside this SSBU-Arena.exe (or its game is not built yet)");
                if (a.Mode != OsMode.Uninstall) try { o.Log = Installer.OpenLog(Path.Combine(Core.Build, @"logs\os_action.log")); } catch { }
                using (var launcher = new Mutex(false, OsLocks.Launcher))
                using (var setup = new Mutex(false, OsLocks.Setup))
                {
                    bool hold = false, mine = false;
                    try
                    {
                        try { hold = launcher.WaitOne(0); } catch (AbandonedMutexException) { hold = true; }
                        if (!hold) throw new Stop(OsCode.Busy, OsLocks.BusyText(OsLocks.Exists(OsLocks.Play), false, false));      // (Setup: our own mutex above, always there)
                        try { mine = setup.WaitOne(0); } catch (AbandonedMutexException) { mine = true; }
                        if (!mine) throw new Stop(OsCode.Busy, OsLocks.BusyText(false, true, false));
                        if (OsLocks.Exists(OsLocks.Page)) throw new Stop(OsCode.Busy, OsLocks.BusyText(false, false, true));
                        if (a.ActionName != "install-codecs" && OsSetup.GameRunningHere(Core.Work)) throw new Stop(OsCode.GameRunning, "SSBU Arena's game is running: close it, then try again");
                        Updater.Log("action (OpenSmash): " + op);
                        switch (op)
                        {
                            case "uninstall": return Uninstall(a);
                            case "repair-files": return RepairFiles(a);
                            case "repair-code": return RepairCode(a);
                            case "prepare-shaders": return PrepareShaders();
                            case "delete-shaders": return DeleteShaders();
                            case "make-stages": return MakeStages();
                            case "install-codecs": return InstallCodecs();
                            case "benchmark": return Benchmark();
                        }
                        throw new Stop(OsCode.BadArguments, "unknown action " + op);
                    }
                    finally
                    {
                        if (mine) try { setup.ReleaseMutex(); } catch { }
                        if (hold) try { launcher.ReleaseMutex(); } catch { }
                    }
                }
            }
            catch (Stop s)
            {
                o.Emit(OsProtocol.Error2(s.Code, s.Message, s.Kv));
                try { Updater.Log("action (OpenSmash) " + op + ": " + OsProtocol.Name(s.Code) + ": " + s.Message); } catch { }
                return (int)s.Code;
            }
            catch (Exception e)
            {
                o.Emit(OsProtocol.Error2(OsCode.Internal, e.GetType().Name + ": " + e.Message));
                try { Updater.Log("action (OpenSmash) " + op + ": internal error: " + e); } catch { }
                return (int)OsCode.Internal;
            }
            finally { try { o.Log?.Dispose(); } catch { } }
        }

        // ------------------------------------------------------------ repair-files (MainWindow.FileCheck_Click / StartRepair)
        static int RepairFiles(OsArgs a)
        {
            Core.Load();
            Progress("check", "Checking the game files", 0);
            Core.EnsureArenaMenu();      // (0.2.50) the Arena menu is not in the file list when the setup could not make it: made here
            if (!FileCheck.HasList)
            {
                int n = FileCheck.Write();
                Updater.Log("file check (OpenSmash): list made, " + n + " files");
                return Done("list_made", "files", n, "msg", "No list of the files yet: made from the files as they are now. The next check compares against it.");
            }
            DateTime last = DateTime.MinValue;
            var bad = FileCheck.Check(!a.Full, (i, n) =>
            {
                if ((DateTime.UtcNow - last).TotalSeconds < 1 && i != n) return;
                last = DateTime.UtcNow;
                Progress("check", "Checking the game files", n > 0 ? Math.Round(5.0 * i / n, 1) : 0, i + "/" + n);      // 0-5 %: the repair goes on from there
            });
            Updater.Log("file check (OpenSmash, " + (a.Full ? "full" : "sizes") + "): " + bad.Count + " problem(s)");
            if (bad.Count == 0)
            {
                if (!Core.ArenaMenuOk) throw new Stop(OsCode.ArenaMenu, "The game files are fine, but the Arena menu could not be made (" + Core.ArenaMenuOffReason() + "). See build\\logs\\arena_menu.log.");
                return Done("ok", "msg", "All the files are fine" + (a.Full ? "." : " (sizes; --full also reads their content)."));
            }
            var list = bad.Select(b => b.ToString()).ToList();
            Info(bad.Count + " file(s) to repair", "problems", list.Take(50).ToList());
            if (!FileCheck.CanRepair) throw new Stop(OsCode.GameFiles, "This copy has no setup (a portable copy): copy these files again from the copy it was made from.", "problems", list.Take(50).ToList());
            string py = Installer.Python;
            if (py == null) throw new Stop(OsCode.ToolsFailed, "The setup's Python is missing: run --setup-from-opensmash again.");
            Progress("repair", "Marking the files to make again", 5);
            var psi = new ProcessStartInfo(py, "-u scripts\\verify.py repair --build " + Installer.Q(Core.Build) + (a.Full ? "" : " --quick"))
            { WorkingDirectory = Core.Repo, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
            using (var p = Process.Start(psi))
            {
                var err = p.StandardError.ReadToEndAsync();
                string outp = p.StandardOutput.ReadToEnd();
                p.WaitForExit();
                string all = (outp + err.Result).Trim();
                Updater.Log("verify.py repair (" + p.ExitCode + "):\n" + all);
                o.LogLine(all);
                if (p.ExitCode != 0) throw new Stop(OsCode.InstallFailed, "The repair stopped: " + all.Split('\n').LastOrDefault());
            }
            RunInstall(py, "Making the files again");
            var after = FileCheck.Check(true, null);
            if (after.Count > 0) throw new Stop(OsCode.GameFiles, after.Count + " file(s) are still missing or changed after the repair: " + string.Join("; ", after.Take(8)), "problems", after.Select(b => b.ToString()).Take(50).ToList());
            return Done("repaired", "files", bad.Count);
        }

        // ------------------------------------------------------------ repair-code (MainWindow.CheckGameCode / RepairGameCode)
        static int RepairCode(OsArgs a)
        {
            Core.Load(false);
            string why = GameCode.Mismatch();
            if (why == null && !a.Full) return Done("up_to_date", "msg", "The game DLL matches this version: nothing to build (--full builds it again anyway).");
            if (why != null) Updater.Log("game code: " + why);
            string py = Installer.Python;
            if (py == null) throw new Stop(OsCode.ToolsFailed, "The setup's Python is missing: run --setup-from-opensmash again.");
            if (!GameCode.PrepareRepair(out var err)) throw new Stop(OsCode.InstallFailed, "Could not prepare the repair: " + err);
            Updater.Log("game code (OpenSmash): repair: the game DLL removed, compile / link run again");
            RunInstall(py, "Building the game code again");
            string still = GameCode.Mismatch();
            if (still != null) throw new Stop(OsCode.GameCode, "The game DLL still does not match this version after the repair (" + still + "): run --setup-from-opensmash again.");
            return Done("repaired");
        }

        /// <summary>scripts\install.py as the window's setup screen runs it for a repair (Installer.Arguments, the install's own
        /// build folder), its "##ssbu" events as progress lines; a failure stops with install_failed / build_failed</summary>
        static void RunInstall(string py, string title)
        {
            // (test 03/12) as the window's repair, plus: the shared game data named (install.py's "Find your game files" otherwise
            // takes whatever game files it finds on the PC: on a PC with another extracted dump it moved a shared 13.0.5 install to
            // that 13.0.4 dump and rebuilt everything) and no shortcuts (OpenSmash's install has none; the repair made the Desktop's
            // "SSBU Arena" point to the repaired install)
            var c = new SetupChoice { Location = Core.Build };
            Installer.KeepOpenSmash(c);      // (fix/0281: the same rule as the window's repair)
            c.NoShortcuts = true;
            string shared = c.Shared;
            string args = Installer.Arguments(c);
            if (shared != null && !args.Contains("--shared-data")) throw new Stop(OsCode.InstallFailed, "This install's setup cannot be told to keep OpenSmash Ultimate's game files: run --setup-from-opensmash instead.");
            Updater.Log("action (OpenSmash): install.py " + args);
            var prog = new OsProgress();
            var sw = Stopwatch.StartNew();
            var js = new JavaScriptSerializer { MaxJsonLength = 16 << 20 };
            string failedStep = null, errMsg = null, errHint = null, errAction = null;
            object[] errFields = new object[0];
            DateTime lastEmit = DateTime.MinValue;
            double shown = 0;      // the bar never goes back (a step skipped after its progress shrinks its share)
            Action<string> emit = detail =>
            {
                lastEmit = DateTime.UtcNow;
                string st = prog.Current;
                shown = Math.Max(shown, prog.Percent);
                o.Emit(OsProtocol.Event2("progress", "phase", st == null ? "install" : OsProtocol.PhaseOf(st), "step", st, "title", st == null ? title : prog.Title,
                                         "percent", shown, "eta_s", prog.EtaSeconds(sw.Elapsed.TotalSeconds), "detail", detail));
            };
            var psi = new ProcessStartInfo(py, args)
            {
                WorkingDirectory = Core.Repo, UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            };
            ProcessEnv.Set(psi, "PYTHONIOENCODING", "utf-8");
            PythonRoots.Give(psi, Core.Repo);
            int rc;
            using (var p = new Process { StartInfo = psi })
            {
                p.ErrorDataReceived += (s, e) => { if (e.Data != null) o.LogLine(e.Data); };      // (fix/0281) Emit's lock: the two threads wrote the log at once
                try { p.Start(); }
                catch (Exception e) { throw new Stop(OsCode.ToolsFailed, "the setup's Python could not start: " + e.Message); }
                p.BeginErrorReadLine();
                string line;
                while ((line = p.StandardOutput.ReadLine()) != null)
                {
                    if (!line.StartsWith("##ssbu ")) { o.LogLine(line); continue; }
                    Dictionary<string, object> ev;
                    try { ev = js.Deserialize<Dictionary<string, object>>(line.Substring(7)); } catch { continue; }
                    string kind = ev.TryGetValue("ev", out var k) ? k as string : null;
                    string id = ev.TryGetValue("id", out var x) ? x as string : null;
                    double now = sw.Elapsed.TotalSeconds;
                    if (kind == "plan" && ev.TryGetValue("steps", out var stp) && stp is System.Collections.ArrayList list)
                        prog.Plan(list.OfType<Dictionary<string, object>>().Select(d => Tuple.Create(d["id"] as string, d.TryGetValue("title", out var t) ? t as string : null,
                                                                                                    d.TryGetValue("est_s", out var es) ? Convert.ToDouble(es) : 1.0)));
                    else if (kind == "step" && id != null)
                    {
                        string state = ev.TryGetValue("state", out var sv) ? sv as string : "";
                        double secs = ev.TryGetValue("secs", out var sc) && sc != null ? Convert.ToDouble(sc) : 0;
                        prog.Step(id, state, secs, now);
                        if (state == "fail") { failedStep = id; errMsg = ev.TryGetValue("msg", out var fm) ? fm as string : null; }
                        if (state == "start" || state == "fail") emit(state == "fail" ? errMsg : null);
                    }
                    else if (kind == "progress" && id != null)
                    {
                        double done = ev.TryGetValue("done", out var dv) ? Convert.ToDouble(dv) : 0, total = ev.TryGetValue("total", out var tv) ? Convert.ToDouble(tv) : 0;
                        bool est = !ev.TryGetValue("est", out var ev2) || !(ev2 is bool b) || b;
                        prog.Progress(id, done, total, est, now);
                        if ((DateTime.UtcNow - lastEmit).TotalSeconds >= 2) emit(est ? null : string.Format("{0:0}/{1:0}", done, total));
                    }
                    else if (kind == "error")
                    {
                        errMsg = ev.TryGetValue("msg", out var em) ? em as string : errMsg;
                        errHint = ev.TryGetValue("hint", out var eh) ? eh as string : null;
                        errAction = ev.TryGetValue("action", out var ea) ? ea as string : null;
                        errFields = OsProtocol.DamagedFields(ev);
                    }
                }
                p.WaitForExit();
                rc = p.ExitCode;
            }
            Updater.Log("action (OpenSmash): install.py ended (" + rc + ") in " + Math.Round(sw.Elapsed.TotalSeconds) + " s");
            if (rc != 0 && errAction == OsProtocol.DamagedAction)      // (fix/0281) 15: OpenSmash's game data is damaged
                throw new Stop(OsCode.OpenSmashDataDamaged, errMsg + (string.IsNullOrEmpty(errHint) ? "" : " " + errHint), new object[] { "step", failedStep, "hint", errHint }.Concat(errFields).ToArray());
            if (rc != 0)
                throw new Stop(OsProtocol.InstallError(failedStep, errMsg), (errMsg ?? "the setup stopped (exit code " + rc + ")") + (string.IsNullOrEmpty(errHint) ? "" : " " + errHint) +
                               " (log: " + Path.Combine(Core.Build, @"logs\os_action.log") + ")", "step", failedStep);
        }

        // ------------------------------------------------------------ shaders, stages, codecs
        static int PrepareShaders()
        {
            Core.Load();
            if (Core.ShadersState() == "ready") { FirstStart(); return Done("prepared"); }
            if (!Core.CanPrepare()) return Done("not_supported", "msg", "This build of the game cannot prepare its shaders outside the game yet: it prepares them itself at its first start.");
            try { OsPlay.Prepare(o, false); }
            catch (InvalidOperationException e) { throw new Stop(OsCode.LaunchFailed, e.Message, "hint", e.Message.Contains("ssbu_glslang.dll") ? "graphics" : null); }
            FirstStart();
            return Done(Core.ShadersState() == "not_supported" ? "not_supported" : "prepared");
        }

        static void FirstStart() => Core.PrepareFirstStart(t => Progress("finish", t));

        static int DeleteShaders()
        {
            Core.Load(false);
            Progress("shaders", "Deleting the prepared shaders");
            try { if (Directory.Exists(Core.VkCache)) Directory.Delete(Core.VkCache, true); }
            catch (Exception e) { throw new Stop(OsCode.Internal, "Some files could not be deleted: " + e.Message); }
            Core.ShaderStamp = "";
            Core.NoAccountFile = true;
            Core.Save();
            return Done("deleted", "msg", "Shaders deleted: the next PLAY prepares them again.");
        }

        static int MakeStages()
        {
            Core.Load(false);
            if (Core.StagesReady()) return Done("up_to_date");
            Progress("stages", "Preparing the stage backgrounds from your game files");
            if (!Core.MakeStages()) throw new Stop(OsCode.InstallFailed, "The stage backgrounds could not be prepared from the game files.");
            return Done("made");
        }

        static int InstallCodecs()
        {
            Core.Load(false);
            Progress("check", "Checking the video codecs");
            Core.CheckFiles(out var missing);
            if (missing.Count == 0) return Done("up_to_date");
            bool noStore = false;
            foreach (var m in missing)
            {
                var p = m.Split('|');
                Progress("codecs", "Installing " + p[1]);
                if (Core.InstallCodec(p[0]) == CodecInstall.Result.Failed) noStore = true;      // (fix/launcher-no-store) no winget, no Store
            }
            Core.CheckFiles(out var still);
            if (still.Count > 0) throw new Stop(OsCode.Codecs, noStore ? CodecInstall.ManualText(still) : "Not installed: " + string.Join(", ", still.Select(m => m.Split('|')[1])) + ". Install them from the Microsoft Store.", "missing", still.Select(m => m.Split('|')[1]).ToList());
            return Done("installed", "packages", missing.Select(m => m.Split('|')[1]).ToList());
        }

        // ------------------------------------------------------------ benchmark (headless --action benchmark for OpenSmash)
        static void KillBenchGame(DateTime startedUtc)
        {
            try
            {
                string name = Path.GetFileNameWithoutExtension(Bench.ExePath);
                foreach (var x in Process.GetProcessesByName(name))
                    try { if (x.StartTime.ToUniversalTime() >= startedUtc.AddSeconds(-5)) x.Kill(); } catch { }
            }
            catch { }
        }

        static int Benchmark()
        {
            Core.Load();
            string why = Bench.NotPossible();
            if (why != null) throw new Stop(OsCode.GameFiles, why);
            if (Core.CanPrepare() && Core.NeedsPrepare())
            {
                Progress("shaders", "Preparing shaders before the benchmark (first time only)", 0);
                try { OsPlay.Prepare(o, false); }
                catch (InvalidOperationException e) { throw new Stop(OsCode.LaunchFailed, e.Message, "hint", e.Message.Contains("ssbu_glslang.dll") ? "graphics" : null); }
            }
            if (Bench.NeedsSave())
            {
                Progress("save", "Preparing the benchmark's save file (first time only)", 0);
                string sr = Bench.MakeSave();
                if (!string.IsNullOrEmpty(sr)) Updater.Log("benchmark (OpenSmash): " + sr);
                if (Bench.NeedsSave()) throw new Stop(OsCode.LaunchFailed, "The benchmark's save could not be made: " + sr);
            }

            var plan = BenchFallback.RetryEnabled
                ? BenchFallback.Plan(Bench.CurrentResolutionScale(), Core.StageBg, stagesAvailable: true)
                : new List<BenchOverride> { new BenchOverride() };
            var attempts = new List<string>();
            Bench.Result finalRes = null;
            Bench.Result prevRes = null;

            for (int attempt = 0; attempt < plan.Count; attempt++)
            {
                var ov = plan[attempt];
                bool stageBgApplied = false;
                if (ov.BlackStageBg)
                {
                    if (!Core.StagesReady())
                    {
                        Progress("stages", "Preparing black stage backgrounds for fallback retry (" + (attempt + 1) + "/" + plan.Count + ")", 5, ov.Label);
                        if (!Core.MakeStages())
                        {
                            Updater.Log("benchmark (OpenSmash): black stage backgrounds could not be prepared; checking scale-only fallback");
                            var fallback = BenchFallback.Plan(Bench.CurrentResolutionScale(), Core.StageBg, stagesAvailable: false);
                            if (attempt >= fallback.Count)
                            {
                                finalRes = prevRes;
                                break;
                            }
                            plan = fallback;
                            ov = plan[attempt];
                        }
                    }
                    stageBgApplied = ov.BlackStageBg && Core.StagesReady();
                }

                DateTime t0 = DateTime.UtcNow;
                string titlePrefix = attempt == 0
                    ? "Running 60 FPS benchmark"
                    : "Retrying with " + ov.Label + " (" + (attempt + 1) + "/" + plan.Count + ")";
                Progress("bench", titlePrefix, 0, "Starting the game");
                Process p;
                try { p = Bench.Start(ov); }
                catch (Exception ex) { throw new Stop(OsCode.LaunchFailed, "Could not start the benchmark: " + ex.Message); }

                using (p)
                {
                    try
                    {
                        while (!p.WaitForExit(1000))
                        {
                            var el = DateTime.UtcNow - t0;
                            string what = Bench.Phase(out double share, out bool fought);
                            double byTime = Math.Min(0.97, el.TotalSeconds / 150.0);
                            double pct = Math.Round(Math.Max(share, Math.Min(byTime, share + 0.2)) * 100.0, 1);
                            o.Emit(OsProtocol.Event2("progress", "phase", "bench", "title", titlePrefix, "percent", pct,
                                                     "detail", what + " (" + (int)el.TotalMinutes + ":" + el.Seconds.ToString("00") + ")",
                                                     "attempt", attempt + 1, "attempts_total", plan.Count, "override", ov.Label));
                            if (el > Bench.Limit)
                            {
                                Updater.Log("benchmark (OpenSmash): over " + Bench.Limit.TotalMinutes + " minutes, stopped");
                                KillBenchGame(t0);
                                try { if (!p.HasExited) p.Kill(); } catch { }
                                break;
                            }
                            if (!fought && el > Bench.NoFightLimit)
                            {
                                Updater.Log("benchmark (OpenSmash): no fight after " + Bench.NoFightLimit.TotalSeconds + " s, stopped");
                                KillBenchGame(t0);
                                try { if (!p.HasExited) p.Kill(); } catch { }
                                break;
                            }
                        }
                    }
                    finally
                    {
                        KillBenchGame(t0);
                    }
                }

                double total = (DateTime.UtcNow - t0).TotalSeconds;
                var r = Bench.Collect(total, out string error, ov, stageBgApplied, attempts);
                if (r == null) throw new Stop(OsCode.LaunchFailed, error ?? "The benchmark ended without results.");
                attempts = r.Attempts ?? attempts;
                var m = Bench.Sec(r, "match") ?? Bench.Sec(r, "rollback");
                double fps = Bench.Num(m, "fps_avg");
                double late = Bench.Num(m, "late_pct");
                Info(attempts[attempts.Count - 1],
                     "attempt", attempt + 1, "attempts_total", plan.Count, "override", ov.Label,
                     "eligible", r.Eligible == true, "fail_fast", r.FailFast,
                     "fps_avg", double.IsNaN(fps) ? null : (object)Math.Round(fps, 2),
                     "late_pct", double.IsNaN(late) ? null : (object)Math.Round(late, 2),
                     "reason", r.EligibilityReason);

                finalRes = r;
                if (r.Eligible == true) break;
                prevRes = r;
                if (attempt + 1 < plan.Count) Bench.ArchiveAttemptLog(attempt + 1);
            }

            if (finalRes == null) throw new Stop(OsCode.LaunchFailed, "The benchmark did not produce a result.");
            var fm = Bench.Sec(finalRes, "match") ?? Bench.Sec(finalRes, "rollback");
            var fo = Bench.Sec(finalRes, "rollback");
            var eff = new BenchOverride { ResolutionScale = finalRes.AppliedScale, BlackStageBg = finalRes.AppliedBlackBg };
            string resultCode = finalRes.Eligible == true ? (finalRes.FallbackUsed ? "passed_fallback" : "passed") : "failed";
            var passCheck = Bench.CheckPass();
            bool benchOk = !BenchPass.GateEnabled || passCheck.Ok;
            double? N(Dictionary<string, object> sec, string key) { double v = Bench.Num(sec, key); return double.IsNaN(v) ? (double?)null : Math.Round(v, 2); }
            return Done(resultCode,
                        "eligible", finalRes.Eligible == true,
                        "fallback_used", finalRes.FallbackUsed,
                        "applied_scale", finalRes.AppliedScale.HasValue ? finalRes.AppliedScale.Value.ToString("0.##", CultureInfo.InvariantCulture) : null,
                        "applied_black_bg", finalRes.AppliedBlackBg,
                        "applied_label", eff.Label,
                        "fps_avg", N(fm, "fps_avg"),
                        "fps_low1", N(fm, "fps_low1"),
                        "late_pct", N(fm, "late_pct"),
                        "rb_ms_avg", N(fo, "rb_ms_avg"),
                        "rb_over_pct", N(fo, "rb_over_pct"),
                        "fail_fast", finalRes.FailFast,
                        "reason", finalRes.EligibilityReason,
                        "attempts", finalRes.Attempts ?? new List<string>(),
                        "summary", Bench.Summary(finalRes),
                        "bench_ok", benchOk,
                        "bench_code", benchOk ? null : passCheck.Code,
                        "bench_reason", benchOk ? null : passCheck.Reason);
        }

        // ------------------------------------------------------------ uninstall
        static string Full(string p) { try { return Paths.DirNoSlash(Path.GetFullPath(p)); } catch { return null; } }
        static bool Inside(string p, string dir) => p != null && dir != null && (string.Equals(p, dir, StringComparison.OrdinalIgnoreCase) || p.StartsWith(dir + "\\", StringComparison.OrdinalIgnoreCase));

        /// <summary>why this folder must not be removed as SSBU Arena's, or null</summary>
        static string Refuse(string dir, string os)
        {
            if (dir == null) return "no folder";
            if (Path.GetPathRoot(dir).TrimEnd('\\').Equals(dir.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) return "the top of a drive";
            if (SharedData.IsOpenSmash(dir)) return "an OpenSmash Ultimate install";
            // (fix/0281) a developer's git checkout (build\SSBU Arena.exe, setup.py link's copy, belongs to the checkout above it)
            if (Directory.Exists(Path.Combine(dir, ".git")) || File.Exists(Path.Combine(dir, ".git"))) return "a git checkout (a developer's copy of SSBU Arena)";
            // (fix/0281) inside an OpenSmash Ultimate install even when this install does not link to it (shared_from.json gone)
            for (string up = Path.GetDirectoryName(dir); !string.IsNullOrEmpty(up); up = Path.GetDirectoryName(up))
                if (SharedData.IsOpenSmash(up)) return "it is inside an OpenSmash Ultimate install (" + up + ")";
            if (os != null && (Inside(os, dir) || Inside(dir, os))) return "OpenSmash Ultimate's folder is inside it, or it is inside OpenSmash Ultimate's folder";
            foreach (var sf in new[] { Environment.SpecialFolder.UserProfile, Environment.SpecialFolder.Desktop, Environment.SpecialFolder.MyDocuments, Environment.SpecialFolder.ProgramFiles,
                                       Environment.SpecialFolder.ProgramFilesX86, Environment.SpecialFolder.Windows, Environment.SpecialFolder.LocalApplicationData, Environment.SpecialFolder.ApplicationData })
            {
                string f = Full(Environment.GetFolderPath(sf));
                if (!string.IsNullOrEmpty(f) && Inside(f, dir)) return "a system or user folder (" + f + ") is inside it";
            }
            return null;
        }

        static int Uninstall(OsArgs a)
        {
            Core.Load(false);
            string root = Full(Core.Repo), build = Full(Core.Build), self = Full(Updater.ExePath), saves = Full(Core.Saves);
            string os = null;
            try { os = Full(SharedData.LinkedFrom()); } catch { }
            if (!File.Exists(Path.Combine(root, @"scripts\setup.py"))) throw new Stop(OsCode.InstallDirInvalid, root + " is not an SSBU Arena install (no scripts\\setup.py)");
            string why = Refuse(root, os);
            if (why != null) throw new Stop(OsCode.InstallDirInvalid, "SSBU Arena's folder " + root + " is not removed: " + why);
            var targets = new List<string> { root };
            if (!Inside(build, root))
            {
                string wb = Refuse(build, os);
                if (wb != null || !(File.Exists(Path.Combine(build, "state.json")) || Directory.Exists(Path.Combine(build, "work"))))
                    throw new Stop(OsCode.InstallDirInvalid, "SSBU Arena's build folder " + build + " is not removed: " + (wb ?? "it does not look like SSBU Arena's"));
                targets.Add(build);
            }
            var keep = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            if (a.KeepSaves && saves != null) keep.Add(saves);
            bool savesInside = saves != null && targets.Any(t => Inside(saves, t));
            Progress("uninstall", a.DryRun ? "Measuring what would be removed" : "Removing SSBU Arena", 0);
            // (fix/uninstall-0281) only what is SSBU Arena's (UninstallPlan.cs): a folder that also holds other things keeps them and itself
            var plans = targets.Select(t => t == root ? UninstallPlan.ForRoot(root, self, InstallFolder.ShellFolder(root, true) != null)
                                                      : UninstallPlan.ForBuild(t, self, InstallFolder.ShellFolder(t, true) != null)).ToList();
            long bytes = 0; int files = 0, left = 0;
            var leftList = new List<string>();
            foreach (var p in plans)
                Apply(p, keep, self, a.DryRun, ref bytes, ref files, ref left, leftList);
            var entries = plans.SelectMany(p => p.Entries()).ToList();
            var notArena = plans.SelectMany(p => p.NotArena).ToList();
            // a folder stays: it holds other things or is one of the user's own folders, or the saves are kept inside it
            var foldersKept = plans.Where(p => p.Shared || keep.Any(k => Inside(k, p.Dir))).Select(p => p.Dir).ToList();
            bool rootGoes = !foldersKept.Contains(root);
            bool pathFile = false;
            if (InstallPath.On)
                try
                {
                    string f = InstallPath.File;
                    string named = File.Exists(f) ? Full((File.ReadLines(f, Encoding.UTF8).FirstOrDefault() ?? "").Trim()) : null;
                    if (named != null && Inside(named, root)) { pathFile = true; if (!a.DryRun) File.Delete(f); }
                }
                catch { }
            double gb = Math.Round(bytes / 1073741824.0, 2);
            var kept = keep.Where(Directory.Exists).ToList();
            // (fix/uninstall-0281) added keys: entries (the top-level entries removed or emptied), not_arena (what stays because it is not
            // SSBU Arena's; at most 50, not_arena_count all of them), folders_kept (the install / build folder that stays)
            var more = new object[] { "not_arena", notArena.Take(50).ToList(), "not_arena_count", notArena.Count, "folders_kept", foldersKept };
            if (a.DryRun)
                return Done("dry_run", new object[] { "remove", targets, "remove_entries", entries, "files", files, "gb", gb, "kept", kept, "install_path_file", pathFile,
                                                      "saves_outside", saves != null && !savesInside ? saves : null }.Concat(more).ToArray());
            // this exe last: a hidden cmd removes it (and its folder, and the install folder, when they are SSBU Arena's and empty) once
            // this process has ended. rmdir without /s removes only an empty folder; never a folder that stays (Downloads, D:\Games...)
            if (self != null && Inside(self, root) && File.Exists(self))
            {
                string selfDir = Full(Path.GetDirectoryName(self));
                string cmd = "/d /c ping -n 3 127.0.0.1 >nul & del /f /q " + Installer.Q(self)
                             + (!string.Equals(selfDir, root, StringComparison.OrdinalIgnoreCase) ? " & rmdir " + Installer.Q(selfDir) : "")
                             + (rootGoes ? " & rmdir " + Installer.Q(root) : "");
                try { Process.Start(new ProcessStartInfo(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe"), cmd) { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Path.GetTempPath() }); }
                catch (Exception e) { leftList.Add(self + " (" + e.Message + ")"); }
            }
            Updater.Log("uninstall (OpenSmash): " + files + " files, " + gb + " GB" + (left > 0 ? ", " + left + " left" : "")
                        + (notArena.Count > 0 ? ", " + notArena.Count + " not SSBU Arena's kept" : "") + (foldersKept.Count > 0 ? ", folders kept: " + string.Join(", ", foldersKept) : ""));
            return Done("removed", new object[] { "removed", targets, "removed_entries", entries, "files", files, "gb", gb, "kept", kept, "left", leftList.Take(20).ToList(),
                                                  "install_path_file", pathFile, "saves_outside", saves != null && !savesInside ? saves : null }.Concat(more).ToArray());
        }

        /// <summary>(fix/uninstall-0281) a plan carried out (or only counted: dry): its whole entries with Remove (links as links, an
        /// OpenSmash folder kept, the saves kept), its single files, its emptied folders; the folder itself only when it is not shared
        /// and ends up empty</summary>
        static void Apply(UninstallPlan p, HashSet<string> keep, string self, bool dry, ref long bytes, ref int files, ref int left, List<string> leftList)
        {
            foreach (var e in p.Whole)
            {
                string full = Full(e);
                if (full == null || keep.Contains(full)) continue;
                FileAttributes at;
                try { at = File.GetAttributes(full); } catch { continue; }
                try
                {
                    if ((at & FileAttributes.ReparsePoint) != 0)
                    {
                        if (!dry) { if ((at & FileAttributes.Directory) != 0) Directory.Delete(full, false); else File.Delete(full); }
                        files++;
                        continue;
                    }
                    if ((at & FileAttributes.Directory) != 0)
                    {
                        if (SharedData.IsOpenSmash(full)) { left++; if (leftList.Count < 20) leftList.Add(full + " (an OpenSmash Ultimate install: kept)"); continue; }
                        Remove(full, keep, self, dry, ref bytes, ref files, ref left, leftList);
                        continue;
                    }
                    DeleteFile(full, at, dry, ref bytes, ref files);
                }
                catch (Exception ex) { left++; if (leftList.Count < 20) leftList.Add(full + " (" + ex.GetType().Name + ")"); }
            }
            foreach (var f in p.Files)
            {
                try { DeleteFile(f, File.GetAttributes(f), dry, ref bytes, ref files); }
                catch (Exception ex) { left++; if (leftList.Count < 20) leftList.Add(f + " (" + ex.GetType().Name + ")"); }
            }
            if (dry) return;
            foreach (var d in p.Folders)
                try { Directory.Delete(d, false); } catch (Exception ex) { left++; if (leftList.Count < 20) leftList.Add(d + " (" + ex.GetType().Name + ")"); }
            if (!p.Shared && !keep.Any(k => Inside(k, p.Dir)) && !(self != null && Inside(self, p.Dir)))
                try { Directory.Delete(p.Dir, false); } catch (Exception ex) { left++; if (leftList.Count < 20) leftList.Add(p.Dir + " (" + ex.GetType().Name + ")"); }
        }

        static void DeleteFile(string full, FileAttributes at, bool dry, ref long bytes, ref int files)
        {
            long len = new FileInfo(full).Length;
            if (!dry)
            {
                if ((at & FileAttributes.ReadOnly) != 0) File.SetAttributes(full, at & ~FileAttributes.ReadOnly);
                File.Delete(full);
            }
            bytes += len; files++;
            if (files % 2000 == 0) Progress("uninstall", dry ? "Measuring what would be removed" : "Removing SSBU Arena", null, files + " files");
        }

        /// <summary>a folder's content removed, never following a link (a junction or symbolic link into OpenSmash's folder is removed as a
        /// link); keep: folders left as they are (and their parents); self: this exe (removed after this process ends)</summary>
        static void Remove(string dir, HashSet<string> keep, string self, bool dry, ref long bytes, ref int files, ref int left, List<string> leftList)
        {
            if (!Directory.Exists(dir)) return;
            bool keepUnder = keep.Any(k => Inside(k, dir) && !string.Equals(k, dir, StringComparison.OrdinalIgnoreCase));
            if (keep.Contains(dir)) return;
            foreach (var e in Directory.EnumerateFileSystemEntries(dir).ToList())
            {
                string full = Full(e);
                if (full == null || keep.Contains(full)) continue;
                FileAttributes at;
                try { at = File.GetAttributes(full); } catch { continue; }
                try
                {
                    if ((at & FileAttributes.ReparsePoint) != 0)
                    {
                        if (!dry) { if ((at & FileAttributes.Directory) != 0) Directory.Delete(full, false); else File.Delete(full); }
                        files++;
                        continue;
                    }
                    if ((at & FileAttributes.Directory) != 0)
                    {
                        // (fix/0281) an OpenSmash Ultimate install found inside (copied or moved there): never entered, kept whole
                        if (SharedData.IsOpenSmash(full)) { left++; if (leftList.Count < 20) leftList.Add(full + " (an OpenSmash Ultimate install: kept)"); continue; }
                        Remove(full, keep, self, dry, ref bytes, ref files, ref left, leftList);
                        continue;
                    }
                    if (self != null && string.Equals(full, self, StringComparison.OrdinalIgnoreCase)) continue;
                    long len = new FileInfo(full).Length;
                    if (!dry)
                    {
                        if ((at & FileAttributes.ReadOnly) != 0) File.SetAttributes(full, at & ~FileAttributes.ReadOnly);
                        File.Delete(full);
                    }
                    bytes += len; files++;
                    if (files % 2000 == 0) Progress("uninstall", dry ? "Measuring what would be removed" : "Removing SSBU Arena", null, files + " files");
                }
                catch (Exception ex) { left++; if (leftList.Count < 20) leftList.Add(full + " (" + ex.GetType().Name + ")"); }
            }
            if (!dry && !keepUnder && !(self != null && Inside(self, dir)))
                try { Directory.Delete(dir, false); } catch (Exception ex) { left++; if (leftList.Count < 20) leftList.Add(dir + " (" + ex.GetType().Name + ")"); }
        }
    }
}
