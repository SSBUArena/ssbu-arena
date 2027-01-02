// SPDX-License-Identifier: GPL-3.0-or-later
// (os-light) SSBU-Arena.exe --setup-from-opensmash "<OpenSmash folder>": the light install OpenSmash Ultimate's launcher starts,
// with no window (OsProtocol.cs has the arguments, exit codes and JSON lines). What it does, in order:
//   1. OpenSmash's folder: an OpenSmash Ultimate install (SharedData.IsOpenSmash) whose game update SSBU Arena handles and
//      whose game data is set up and decrypted.
//   2. the install folder: the install this exe belongs to; else --install-dir; else the install of this PC that
//      %LOCALAPPDATA%\SSBU Arena\install_path.txt names; else "SSBU Arena" beside OpenSmash's folder (the drive the player
//      already gave a big game to, the shared game data is read from there, and the two are found together), else
//      Documents\SSBU Arena. When this exe is elsewhere (OpenSmash's download folder) it copies itself there as SSBU-Arena.exe
//      and runs that copy with the same arguments (--os-child), its lines passed on as they come.
//   3. one setup at a time, SSBU Arena's launcher closed, the game not running; free space checked (OsDisk) before anything is
//      written.
//   4. a newer launcher of the latest release first (as the update window does); a new folder gets the release's sources
//      (Updater.FirstInstall); the private Python (Installer.PrepareTools); shared_gamedata.py check of OpenSmash's data.
//   5. scripts/install.py --no-gui --progress-json --shared-data "<OpenSmash folder>" at below-normal priority (the compilers
//      it starts inherit it): the prebuilt runtime as any install, the game built here (never downloaded). work\gen_cleanup.txt
//      makes scripts/setup.py remove the lifted C after the build (cleanup level A); --cleanup none removes that file.
// Running it again is safe: every step skips what is done (install.py, setup.py), an install already built only updates.
// Its own log: <build>\logs\os_setup.log (no ticket, token or password ever goes through here).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace Arena
{
    /// <summary>the JSON lines: stdout, the status file (whole, then renamed over the old one), the log</summary>
    sealed class OsOut
    {
        readonly string status;
        readonly object gate = new object();
        public StreamWriter Log;
        public Dictionary<string, object> Last;

        public OsOut(string statusFile) { status = string.IsNullOrWhiteSpace(statusFile) ? null : statusFile; }

        public void Emit(Dictionary<string, object> e)
        {
            string line = OsProtocol.Json(e);
            lock (gate)
            {
                Last = e;
                try { Console.Out.WriteLine(line); Console.Out.Flush(); } catch { }
                if (status != null) WriteStatus(line);
                try { Log?.WriteLine(DateTime.Now.ToString("HH:mm:ss ") + line); } catch { }
            }
        }

        /// <summary>(fix/0281) a plain line in the log only, under the same lock as Emit (a child's stderr comes on another thread)</summary>
        public void LogLine(string line)
        {
            lock (gate) try { Log?.WriteLine(line); } catch { }
        }

        /// <summary>a line of a child (the copy in the install folder): passed on as it is, the status file is the child's</summary>
        public void Forward(string line)
        {
            lock (gate)
            {
                try { Console.Out.WriteLine(line); Console.Out.Flush(); } catch { }
                try { if (line.StartsWith("{")) Last = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(line); } catch { }
            }
        }

        void WriteStatus(string line)
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(status)));
                string tmp = status + ".tmp";
                File.WriteAllText(tmp, line + "\n", new UTF8Encoding(false));
                try { if (File.Exists(status)) File.Replace(tmp, status, null); else File.Move(tmp, status); }
                catch (IOException) { File.Copy(tmp, status, true); File.Delete(tmp); }      // (the reader holds it open this moment)
            }
            catch { }
        }
    }

    static class OsSetup
    {
        static string Ver => Updater.Current.ToString(3);

        /// <summary>--setup-from-opensmash and --os-status: the exit code</summary>
        public static int Run(OsArgs a)
        {
            var o = new OsOut(a.StatusFile);
            try
            {
                if (a.Error != null) return Fail(o, a, OsCode.BadArguments, a.Error);
                if (a.Mode == OsMode.Status) return Status(o);
                return Setup(a, o);
            }
            catch (Exception ex) { return Fail(o, a, OsCode.Internal, ex.GetType().Name + ": " + ex.Message); }
            finally { try { o.Log?.Dispose(); } catch { } }
        }

        static int Fail(OsOut o, OsArgs a, OsCode c, string msg, params object[] kv)
        {
            o.Emit(OsProtocol.Error(c, msg, kv));
            try { Updater.Log("opensmash setup: " + OsProtocol.Name(c) + ": " + msg); } catch { }
            if (!a.NoUi && !a.Child && a.Mode == OsMode.Setup) Box(msg);
            return (int)c;
        }

        /// <summary>(without --no-ui) a failure is also said in a message box: someone ran it by hand</summary>
        static void Box(string msg)
        {
            try { System.Windows.MessageBox.Show(msg, "SSBU Arena setup", System.Windows.MessageBoxButton.OK, System.Windows.MessageBoxImage.Warning); } catch { }
        }

        static void Phase(OsOut o, string phase, double pct, string title) =>
            o.Emit(OsProtocol.Event("progress", "phase", phase, "step", null, "title", title, "percent", pct, "eta_s", null));

        static void Info(OsOut o, string msg, params object[] kv)
        {
            var e = OsProtocol.Event("info", "msg", msg);
            for (int i = 0; i + 1 < kv.Length; i += 2) e[(string)kv[i]] = kv[i + 1];
            o.Emit(e);
        }

        static string Full(string p) { try { return Paths.DirNoSlash(Path.GetFullPath(Environment.ExpandEnvironmentVariables(p.Trim().Trim('"')))); } catch { return null; } }

        static bool SameDir(string a, string b) => a != null && b != null && string.Equals(Full(a), Full(b), StringComparison.OrdinalIgnoreCase);

        /// <summary>the install's build folder: build_location.txt (scripts/build_location.py), else &lt;root&gt;\build</summary>
        static string BuildDir(string root)
        {
            try
            {
                string f = Path.Combine(root, "build_location.txt");
                string line = File.Exists(f) ? File.ReadAllLines(f).FirstOrDefault()?.Trim().Trim('"') : null;
                if (!string.IsNullOrEmpty(line)) return Path.GetFullPath(Environment.ExpandEnvironmentVariables(line));
            }
            catch { }
            return Path.Combine(root, "build");
        }

        /// <summary>a folder SSBU Arena may use: missing, empty, or one of its own installs (or only this launcher and its log)</summary>
        static bool ArenaFolder(string dir)
        {
            try
            {
                if (!Directory.Exists(dir)) return true;
                if (File.Exists(Path.Combine(dir, @"scripts\setup.py")) || File.Exists(Path.Combine(dir, @"build\update_manifest.json"))) return true;
                return Directory.EnumerateFileSystemEntries(dir).All(p =>
                {
                    string n = Path.GetFileName(p).ToLowerInvariant();
                    return n.StartsWith("ssbu-arena.exe") || n.StartsWith("ssbu arena.exe") || n == "launcher_update.log" || n.StartsWith(".ssbu-arena-write-test");
                });
            }
            catch { return false; }
        }

        /// <summary>the SSBU Arena install this PC remembers for OpenSmash (install_path.txt, written by the launcher), or null</summary>
        static string KnownInstall()
        {
            if (!InstallPath.On) return null;
            try
            {
                string d = File.Exists(InstallPath.File) ? (File.ReadLines(InstallPath.File, Encoding.UTF8).FirstOrDefault() ?? "").Trim() : null;
                return !string.IsNullOrEmpty(d) && File.Exists(Path.Combine(d, @"scripts\setup.py")) ? Full(d) : null;
            }
            catch { return null; }
        }

        /// <summary>"SSBU Arena" beside OpenSmash's folder when that place can be written, else Documents\SSBU Arena</summary>
        static string DefaultFolder(string os, out string why)
        {
            string parent = Path.GetDirectoryName(os);
            if (parent != null)
            {
                string c = Path.Combine(parent, "SSBU Arena");
                if ((Directory.Exists(c) || InstallFolder.Writable(parent)) && ArenaFolder(c) && InstallFolder.Problem(parent + @"\SSBU Arena") is var p && (p == null || p.StartsWith("Windows does not let")))
                {
                    why = "beside OpenSmash Ultimate: the drive already chosen for the game, where its game data is read from";
                    return c;
                }
            }
            why = "Documents\\SSBU Arena (the place beside OpenSmash cannot be used)";
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "SSBU Arena");
        }

        static int Setup(OsArgs a, OsOut o)
        {
            o.Emit(OsProtocol.Event("start", "op", "setup-from-opensmash", "arena", Ver, "pid", Process.GetCurrentProcess().Id));
            string wine = WineCheck.Version();
            if (wine != null) return Fail(o, a, OsCode.NotSupported, WineCheck.Message(wine));

            // 1. OpenSmash's game files
            Phase(o, "prepare", 1, "Checking OpenSmash Ultimate's game files");
            string os = Full(a.OpenSmash);
            if (os == null || !Directory.Exists(os)) return Fail(o, a, OsCode.OpenSmashNotFound, "OpenSmash Ultimate's folder was not found: " + a.OpenSmash);
            if (!SharedData.IsOpenSmash(os)) return Fail(o, a, OsCode.OpenSmashNotFound, os + " is not an OpenSmash Ultimate install (no tools\\install_windowsmash.ps1 and dump\\modules)");
            if (!File.Exists(Path.Combine(os, @"dump\exefs\main"))) return Fail(o, a, OsCode.OpenSmashNotFound, "OpenSmash Ultimate's game files are not set up yet (dump\\exefs\\main is missing): finish OpenSmash's own setup first");
            string ver = SharedData.Version(os);
            if (ver == null || GameUpdate.Refused(ver)) return Fail(o, a, OsCode.GameVersionUnsupported, "OpenSmash Ultimate's game update is not the one SSBU Arena handles (13.0.5)");
            string mod = Path.Combine(os, @"dump\modules");
            if (!File.Exists(Path.Combine(mod, "romfs_vanilla.cfg")) && !File.Exists(Path.Combine(mod, "romfs.cfg")))
                return Fail(o, a, OsCode.OpenSmashNotFound, "OpenSmash Ultimate's game data is not set up yet (dump\\modules\\romfs.cfg is missing): finish OpenSmash's own setup first");

            // 2. the install folder
            string here = Paths.DirNoSlash(Path.GetDirectoryName(Path.GetFullPath(Updater.ExePath)));
            string target, why;
            if (Core.Repo != null) { target = Core.Repo; why = "the install this SSBU-Arena.exe belongs to"; }
            else if (a.InstallDir != null) { target = Full(a.InstallDir); why = "--install-dir"; }
            else if ((target = KnownInstall()) != null) why = "the SSBU Arena install of this PC (install_path.txt)";
            else target = DefaultFolder(os, out why);
            if (target == null) return Fail(o, a, OsCode.InstallDirInvalid, "the install folder cannot be used: " + a.InstallDir);
            if (target.StartsWith(os + "\\", StringComparison.OrdinalIgnoreCase) || SameDir(target, os))
                return Fail(o, a, OsCode.InstallDirInvalid, "SSBU Arena cannot be installed inside OpenSmash Ultimate's folder: " + target);
            if (!ArenaFolder(target)) return Fail(o, a, OsCode.InstallDirInvalid, target + " is not empty and is not an SSBU Arena install: choose another folder (--install-dir)");
            bool made = !Directory.Exists(target);
            try { Directory.CreateDirectory(target); }
            catch (Exception e) { return Fail(o, a, OsCode.InstallDirInvalid, "the install folder " + target + " cannot be made: " + e.Message); }
            string bad = Core.Repo != null ? null : InstallFolder.Problem(target);
            if (bad != null)
            {
                if (made) try { Directory.Delete(target); } catch { }
                return Fail(o, a, OsCode.InstallDirInvalid, "SSBU Arena cannot be installed in " + target + ": " + bad);
            }
            Info(o, "install folder: " + target + " (" + why + ")", "install_dir", target);
            if (!SameDir(here, target)) return RunInTarget(a, o, target);
            return InTarget(a, o, os, here);
        }

        /// <summary>this exe copied into the install folder (unless a newer one is there) and run there with the same arguments</summary>
        static int RunInTarget(OsArgs a, OsOut o, string target)
        {
            string dst = Path.Combine(target, "SSBU-Arena.exe");
            try
            {
                Version have = null;
                if (File.Exists(dst)) Version.TryParse(FileVersionInfo.GetVersionInfo(dst).FileVersion ?? "", out have);
                if (have == null || have < Updater.Current)
                {
                    FileRetry.Do(() => File.Copy(Updater.ExePath, dst, true));
                    Info(o, "SSBU-Arena.exe copied into the install folder");
                }
            }
            catch (Exception e) { return Fail(o, a, OsCode.Busy, "SSBU-Arena.exe could not be put in " + target + " (" + e.Message + "): is SSBU Arena open?"); }
            var c = a.ToArgs();
            if (!c.Contains("--os-child")) c.Add("--os-child");
            int code = RunChild(dst, c, o);
            if (code != 0 && !a.NoUi && o.Last != null && o.Last.TryGetValue("msg", out var m) && m is string ms) Box(ms);
            return code;
        }

        /// <summary>a copy of the launcher with these arguments; its JSON lines passed on; its exit code</summary>
        static int RunChild(string exe, List<string> args, OsOut o)
        {
            var psi = new ProcessStartInfo(exe, string.Join(" ", args.Select(Installer.Q)))
            {
                WorkingDirectory = Path.GetDirectoryName(exe), UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            };
            using (var p = new Process { StartInfo = psi })
            {
                p.ErrorDataReceived += (s, e) => { };
                p.Start();
                p.BeginErrorReadLine();
                string line;
                while ((line = p.StandardOutput.ReadLine()) != null) o.Forward(line);
                p.WaitForExit();
                return p.ExitCode;
            }
        }

        /// <summary>a game of THIS install runs (its exe under build\work): other installs' games do not matter</summary>
        internal static bool GameRunningHere(string work)
        {
            foreach (var n in Core.GameNames)
                foreach (var p in Process.GetProcessesByName(n))
                {
                    // (fix/0281) the controllers' live test of a page (--pad-live) is not a game (Core.IsPadProbe)
                    try { if (p.MainModule.FileName.StartsWith(work + "\\", StringComparison.OrdinalIgnoreCase) && !Core.IsPadProbe(p)) return true; }
                    catch { }
                    finally { p.Dispose(); }
                }
            return false;
        }

        static int InTarget(OsArgs a, OsOut o, string os, string root)
        {
            string build = BuildDir(root), work = Path.Combine(build, "work");

            // 4a. the latest release: a newer launcher first (the update window's rule), then this run again with it
            Phase(o, "download", 2, "Checking the latest SSBU Arena release");
            Release r = null;
            string relWhy = null;
            try { r = Updater.Latest(); } catch (Exception e) { relWhy = e.Message; }
            if (r != null && Updater.LauncherOutdated(r) && !a.DryRun)
            {
                Phase(o, "download", 3, "Downloading SSBU Arena " + r.Version);
                bool marked = Updater.MarkPending();      // (a stop between here and the game's update: --os-status and --play know the game is the old one)
                try { NewLauncher(r); }
                catch (Exception e) { if (marked) Updater.UnmarkPending(); return Fail(o, a, OsCode.DownloadFailed, "the newer launcher could not be downloaded: " + e.Message); }
                Info(o, "launcher updated to " + r.Version + ": the setup goes on with it");
                return RunChild(Updater.ExePath, a.ToArgs().Concat(a.Child ? new string[0] : new[] { "--os-child" }).ToList(), o);
            }
            bool fresh = !Installer.SourcesThere;
            if (fresh && r == null) return Fail(o, a, OsCode.DownloadFailed, "SSBU Arena's release could not be read from GitHub: " + (relWhy ?? "no release found"));

            // 3. one at a time, nothing of this install running, the space
            using (var me = new Mutex(false, @"Local\SSBUArena.OsSetup"))
            using (var launcher = new Mutex(false, @"Local\SSBUArena.Launcher"))
            {
                bool mine = false, hold = false;
                try
                {
                    try { mine = me.WaitOne(0); } catch (AbandonedMutexException) { mine = true; }
                    if (!mine) return Fail(o, a, OsCode.Busy, "another SSBU Arena setup is running");
                    try { hold = launcher.WaitOne(0); } catch (AbandonedMutexException) { hold = true; }
                    if (!hold) return Fail(o, a, OsCode.Busy, OsLocks.BusyText(OsLocks.Exists(OsLocks.Play), false, OsLocks.Exists(OsLocks.Page)));
                    if (OsLocks.Exists(OsLocks.Page)) return Fail(o, a, OsCode.Busy, OsLocks.BusyText(false, false, true));      // (fix/0281: its controllers' test holds the game's exe)
                    if (GameRunningHere(work)) return Fail(o, a, OsCode.GameRunning, "SSBU Arena's game is running: close it, then try again");
                    return Install(a, o, os, root, build, work, r, fresh);
                }
                finally
                {
                    if (hold) try { launcher.ReleaseMutex(); } catch { }
                    if (mine) try { me.ReleaseMutex(); } catch { }
                }
            }
        }

        /// <summary>the release's launcher in place of this exe (SHA-256 checked), without starting it (Updater.ReplaceLauncher starts it)</summary>
        static void NewLauncher(Release r)
        {
            byte[] exe = Updater.Get(r.LauncherUrl, null, 120000);
            string sha;
            using (var h = System.Security.Cryptography.SHA256.Create()) sha = string.Concat(h.ComputeHash(exe).Select(x => x.ToString("x2")));
            if (!string.Equals(sha, r.LauncherSha, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("the downloaded launcher does not match its SHA-256");
            string me = Updater.ExePath;
            File.WriteAllBytes(me + ".new", exe);
            if (File.Exists(me + ".old")) File.Delete(me + ".old");
            File.Move(me, me + ".old");
            File.Move(me + ".new", me);
        }

        static int Install(OsArgs a, OsOut o, string os, string root, string build, string work, Release r, bool fresh)
        {
            bool built = File.Exists(Path.Combine(work, "ssbu_native.exe")) && File.Exists(Path.Combine(build, "state.json"));
            string oldGame = Core.OldGame;      // made from 13.0.2 / 13.0.4: a whole new build beside it, from OpenSmash's files
            if (oldGame != null) { built = false; Info(o, GameUpdate.Short(oldGame) + ": it is built again from OpenSmash Ultimate's game files; the old one stays until the new one is ready"); }
            bool removed = File.Exists(Path.Combine(work, "gen_removed.json"));
            double need = OsDisk.NeedGb(built, removed, Environment.GetEnvironmentVariable("SSBU_ARENA_OS_NEED_GB"));
            double free;
            string drive = Path.GetPathRoot(root);
            try { free = new DriveInfo(drive).AvailableFreeSpace / 1073741824.0; } catch { free = double.MaxValue; }
            if (free < need)
                return Fail(o, a, OsCode.DiskSpace, string.Format(System.Globalization.CultureInfo.InvariantCulture,
                    "{0:0.0} GB free on {1}, about {2:0} GB needed ({3}): free some space, then try again", free, drive, need, built ? "an update" : "the build of the game, at its peak"),
                    "need_gb", need, "free_gb", Math.Round(free, 1), "drive", drive);
            try { o.Log = Installer.OpenLog(Path.Combine(build, @"logs\os_setup.log")); } catch { }
            Updater.Log("opensmash setup: " + (fresh ? "new install" : "existing install") + " in " + root + ", OpenSmash " + os + ", " + Math.Round(free, 1) + " GB free");
            if (SmartAppControl.CheckOn)      // (fix/0290-install) Smart App Control on: said at the start, not after the build (SmartAppControl.cs)
            {
                int? sac = SmartAppControl.ReadState();
                string warn = SmartAppControl.WarnBefore(sac, true);
                if (warn != null) { Updater.Log("opensmash setup: Smart App Control is on: warned"); Info(o, warn, "warning", "smart_app_control", "smart_app_control", SmartAppControl.Describe(sac)); }
            }

            // 4b. the sources: a new folder gets the release's; a missing file of an install is put back
            if (fresh)
            {
                Phase(o, "download", 3, "Downloading SSBU Arena " + r.Version);
                try { Updater.FirstInstall(r, s => Info(o, s), root); }
                catch (System.Net.WebException e) { return Fail(o, a, OsCode.DownloadFailed, "SSBU Arena could not be downloaded: " + e.Message); }
                catch (InvalidOperationException e) { return Fail(o, a, OsCode.InstallDirInvalid, e.Message); }
                catch (Exception e) { return Fail(o, a, OsCode.InstallFailed, "SSBU Arena's files could not be unpacked: " + e.Message); }
            }
            else if (r != null)
            {
                var miss = Installer.MissingTree();
                if (miss.Count > 0)
                    try { Updater.RepairSources(r, miss, s => Info(o, s), root); }
                    catch (Exception e) { return Fail(o, a, OsCode.DownloadFailed, "missing files of SSBU Arena could not be downloaded again: " + e.Message); }
            }

            // 4c. the private Python
            Phase(o, "tools", 5, "Preparing the tools");
            string py;
            try { py = Installer.PrepareTools(l => { try { o.Log?.WriteLine(l); } catch { } }); }
            catch (Exception e) { return Fail(o, a, OsCode.ToolsFailed, e.Message); }

            // (13.0.5 only) an old install first gets this release's files, as the setup's window does: its own scripts refuse what they
            // do not know yet ("Save disk space": romfs.crypt), and every later step here runs the scripts in the folder
            if (oldGame != null && r != null && !a.DryRun && !Updater.DevCopy && Updater.GameOutdated(r))
            {
                Phase(o, "download", 6, "Downloading SSBU Arena " + r.Version);
                try
                {
                    if (r.SourcesUrl != null) Updater.FirstInstall(r, s => Info(o, s), root, true);      // (test) a local release
                    else if (Installer.UpdateSources(py, l => { try { o.Log?.WriteLine(l); } catch { } }) != 0) throw new IOException("scripts\\update.py did not end well");
                    if (Updater.InstalledCommit() != r.Commit) throw new IOException("the files here are not release " + r.Version + " after the update");
                }
                catch (Exception e) { return Fail(o, a, OsCode.DownloadFailed, "SSBU Arena's new files could not be put in place: " + e.Message + ". The game here stays as it is"); }
            }

            // 4d. OpenSmash's game data, the check install.py makes again before it links (an install with its own copy keeps it)
            bool own = File.Exists(Path.Combine(build, @"dump\romfs\data.arc")) && oldGame == null && !GameUpdate.Refused(SharedData.Version(build));
            // (an update: the scripts here are still the older ones, and their answer does not count - 0.2.92's refuse game data read in place
            // from the encrypted file. install.py gets this release's first, and those check the data before they link it)
            bool update = !fresh && r != null && Updater.GameOutdated(r);
            if (!own && !update)
            {
                Phase(o, "check", 8, "Checking OpenSmash Ultimate's game data");
                string whyNot = CheckShared(py, root, os);
                if (whyNot != null && Installer.ToolsFault != null) return Fail(o, a, OsCode.ToolsFailed, Installer.ToolsFault);      // (0.2.96) the check's Python, not OpenSmash's files
                if (whyNot != null) return Fail(o, a, OsCode.GameFilesInvalid, "OpenSmash Ultimate's game data cannot be shared: " + whyNot);
            }

            // 4e. cleanup level A after the build (scripts/setup.py), or not
            try
            {
                Directory.CreateDirectory(work);
                string pol = Path.Combine(work, "gen_cleanup.txt");
                if (a.Cleanup == "A") File.WriteAllText(pol, "A\r\n(SSBU-Arena.exe --setup-from-opensmash: the lifted C is removed after each build, the objects are kept)\r\n");
                else if (File.Exists(pol)) File.Delete(pol);
            }
            catch (Exception e) { Info(o, "the cleanup setting could not be written: " + e.Message); }

            // 5. install.py
            var args = new StringBuilder("-u scripts\\install.py --no-gui --progress-json");
            if (!a.Shortcuts) args.Append(" --no-shortcuts");
            if (!update) args.Append(" --no-self-update");
            if (!own) args.Append(" --shared-data " + Installer.Q(os));
            if (a.Jobs > 0) args.Append(" --jobs " + a.Jobs);
            string rt = Environment.GetEnvironmentVariable("SSBU_ARENA_OS_RUNTIME");      // (tests) a runtime package of an unpublished commit
            if (!string.IsNullOrEmpty(rt)) args.Append(" --runtime " + Installer.Q(rt));
            if (a.DryRun) args.Append(" --dry-run");
            try
            {
                var cur = Process.GetCurrentProcess();
                cur.PriorityClass = a.Priority == "idle" ? ProcessPriorityClass.Idle : a.Priority == "normal" ? ProcessPriorityClass.Normal : ProcessPriorityClass.BelowNormal;
            }
            catch { }
            string pending = Path.Combine(root, @"build\update_pending.txt");
            if (update && !a.DryRun) try { File.WriteAllText(pending, "an update of the game began and has not ended well yet\n"); } catch { }
            Info(o, update ? "updating to " + r.Version : fresh ? "installing" : "checking the install", "priority", a.Priority);

            var prog = new OsProgress();
            var sw = Stopwatch.StartNew();
            string failedStep = null, errMsg = null, errHint = null, errAction = null;
            object[] errFields = new object[0];      // (fix/0281) OpenSmash's damaged game data: its details
            bool anyBuilt = false, noSources = false;
            DateTime lastEmit = DateTime.MinValue;
            var js = new JavaScriptSerializer { MaxJsonLength = 16 << 20 };
            Action<string> emit = detail =>
            {
                lastEmit = DateTime.UtcNow;
                string st = prog.Current;
                o.Emit(OsProtocol.Event("progress", "phase", st == null ? "install" : OsProtocol.PhaseOf(st), "step", st, "title", st == null ? null : prog.Title,
                                        "percent", prog.Percent, "eta_s", prog.EtaSeconds(sw.Elapsed.TotalSeconds), "detail", detail));
            };
            int rc;
            var psi = new ProcessStartInfo(py, args.ToString())
            {
                WorkingDirectory = root, UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            };
            ProcessEnv.Set(psi, "PYTHONIOENCODING", "utf-8");
            PythonRoots.Give(psi, root);
            using (var p = new Process { StartInfo = psi })
            {
                p.ErrorDataReceived += (s, e) => { if (e.Data != null) try { lock (o) o.Log?.WriteLine(e.Data); } catch { } };
                try { p.Start(); }
                catch (Exception e) { return Fail(o, a, OsCode.ToolsFailed, "the setup's Python could not start: " + e.Message); }
                p.BeginErrorReadLine();
                string line;
                while ((line = p.StandardOutput.ReadLine()) != null)
                {
                    if (!line.StartsWith("##ssbu ")) { try { lock (o) o.Log?.WriteLine(line); } catch { } continue; }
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
                        // the release's files did not arrive: the scripts here (the older release's) say "skip" and would go on and build the
                        // whole game again with themselves. Stopped before their next step: nothing of the game has been touched yet.
                        // (the release's files are here already, only their build had stopped: it goes on, also without GitHub)
                        if (update && id == "update" && state == "skip" && Updater.InstalledCommit() != r.Commit) { noSources = true; try { p.Kill(); } catch { } break; }
                        if (state == "fail") { failedStep = id; errMsg = ev.TryGetValue("msg", out var fm) ? fm as string : null; }
                        if (state == "done" && OsProtocol.PhaseOf(id) == "build" && id != "deps" && id != "stage") anyBuilt = true;
                        if (state == "start" || state == "fail") emit(state == "fail" ? errMsg : null);      // (a step's end: the next one's start says it)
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
            if (noSources) return Fail(o, a, OsCode.DownloadFailed, "SSBU Arena's new files could not be downloaded: check the internet connection and try again. The game here stays as it is");
            if (rc != 0)
            {
                var code = OsProtocol.InstallError(failedStep, errMsg, errAction);
                if (code == OsCode.OpenSmashDataDamaged)      // (fix/0281) 15 with what fixes it and the details (v1 lines carry no action of their own)
                    return Fail(o, a, code, errMsg + (string.IsNullOrEmpty(errHint) ? "" : " " + errHint),
                                new object[] { "step", failedStep, "action", OsProtocol.ActionFor(code), "hint", errHint }.Concat(errFields).ToArray());
                return Fail(o, a, code, (errMsg ?? "the setup stopped (exit code " + rc + ")") + (string.IsNullOrEmpty(errHint) ? "" : " " + errHint) + " (log: " + Path.Combine(build, @"logs\os_setup.log") + ")",
                            "step", failedStep);
            }
            if (update && !a.DryRun) try { File.Delete(pending); } catch { }
            // (R, 27/12) no update could run, but the game here is still marked as older than its launcher: "up_to_date" would leave
            // the player going round, the game's button asking for this setup and this setup finding nothing to do
            else if (!update && !fresh && !a.DryRun && Updater.GameBehind() is string stillBehind)
            {
                if (r?.Commit == null)
                    return Fail(o, a, OsCode.DownloadFailed, "the update could not be read from GitHub (" + stillBehind + "): check the internet connection and try again");
                if (Updater.SourcesBehind())
                    return Fail(o, a, OsCode.DownloadFailed, "the update for this launcher is not on GitHub now (" + stillBehind + "; GitHub has " + r.Version + "): try again later");
                Updater.SetupEndedWell();      // (this launcher's sources, built just now: only the marker was left)
            }

            // 6. done: OpenSmash's launchers find this install from now on
            Phase(o, "finish", 99.5, "Finishing");
            if (!a.DryRun) InstallPath.Publish();
            string gv = null;
            try
            {
                var m = System.Text.RegularExpressions.Regex.Match(File.ReadAllText(Path.Combine(build, "state.json")), "\"game_version\"\\s*:\\s*\"(13\\.0\\.[245])\"");
                if (m.Success) gv = m.Groups[1].Value;
            }
            catch { }
            // (only told: the player deletes it, or not)
            if (!a.DryRun && !own && SharedData.OwnDumpThere)
                Info(o, "SSBU Arena's old copy of the game files is not used any more (" + SharedData.OwnDump + ", about 17 GB): open SSBU Arena's own launcher to delete it", "old_copy", SharedData.OwnDump);
            string result = a.DryRun ? "dry_run" : fresh ? "installed" : update ? "updated" : anyBuilt ? "repaired" : "up_to_date";
            Updater.Log("opensmash setup: " + result + " in " + sw.Elapsed.TotalSeconds.ToString("0") + " s");
            o.Emit(OsProtocol.Event("done", "ok", true, "code", 0, "result", result, "percent", 100.0, "install_dir", root, "exe", Updater.ExePath,
                                    "version", Ver, "game_version", gv, "shared_from", own ? null : os, "cleanup", a.Cleanup, "secs", Math.Round(sw.Elapsed.TotalSeconds)));
            return 0;
        }

        /// <summary>scripts/shared_gamedata.py check: null when OpenSmash's game data can be shared, else why not</summary>
        static string CheckShared(string py, string root, string os)
        {
            if (!File.Exists(Path.Combine(root, @"scripts\shared_gamedata.py"))) return null;      // (an older release: install.py checks)
            var psi = new ProcessStartInfo(py, "-u scripts\\shared_gamedata.py check " + Installer.Q(os))
            { WorkingDirectory = root, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8 };
            ProcessEnv.Set(psi, "PYTHONIOENCODING", "utf-8");
            using (var p = Process.Start(psi))
            {
                var err = p.StandardError.ReadToEndAsync();
                string outp = p.StandardOutput.ReadToEnd();
                if (!p.WaitForExit(15 * 60000)) { try { p.Kill(); } catch { } return "the check of its game data took too long"; }
                if (p.ExitCode == 0) return null;
                string line = outp.Split('\n').Select(l => l.Trim()).LastOrDefault(l => l.StartsWith("not usable:"));
                return line != null ? line.Substring("not usable:".Length).Trim() : "the check failed: " + (err.Result.Trim().Split('\n').LastOrDefault() ?? "");
            }
        }

        /// <summary>--os-status: is SSBU Arena installed beside this exe, built, which version</summary>
        static int Status(OsOut o)
        {
            if (Core.Repo == null)
            {
                o.Emit(OsProtocol.Event("status", "installed", false, "ready", false, "version", Ver, "exe", Updater.ExePath,
                                        "protocol", OsProtocol.Protocol, "min_protocol", OsProtocol.MinProtocol, "commands", OsProtocol.Commands));
                return (int)OsCode.NotInstalled;
            }
            bool ready = File.Exists(Core.Exe) && File.Exists(Path.Combine(Core.Build, "state.json"));
            string gv = ready ? Core.GameVersion() : null;
            // (os-protocol-v2) "v" stays 1 (a v1 reader keeps working); protocol 2 adds the keys after update_pending
            string rev = null;
            try { rev = OsSettings.Rev(); } catch { }
            string shaders = null;
            BenchPassCheck bench = null;
            if (ready) try { Core.Load(false); shaders = Core.ShadersState(); bench = Bench.CheckPass(); } catch { }
            bool benchOk = !BenchPass.GateEnabled || (bench != null && bench.Ok);
            o.Emit(OsProtocol.Event("status", "installed", true, "ready", ready, "version", Ver, "commit", Updater.InstalledCommit(),
                                    "install_dir", Core.Repo, "build_dir", Core.Build, "exe", Updater.ExePath, "game_version", gv,
                                    "shared_from", SharedData.LinkedFrom(), "cleanup", File.Exists(Path.Combine(Core.Work, "gen_cleanup.txt")) ? "A" : "none",
                                    "update_pending", File.Exists(Path.Combine(Core.Repo, @"build\update_pending.txt")) || Updater.GameBehind() != null,
                                    "protocol", OsProtocol.Protocol, "min_protocol", OsProtocol.MinProtocol, "commands", OsProtocol.Commands,
                                    "game_running", GameRunningHere(Core.Work), "launcher_open", OsLocks.WindowOpen(), "setup_running", OsLocks.Exists(OsLocks.Setup),
                                    "play_running", OsLocks.Exists(OsLocks.Play), "settings_rev", rev, "shaders_state", shaders,
                                    "bench_ok", benchOk, "bench_code", benchOk ? null : bench?.Code, "bench_reason", benchOk ? null : bench?.Reason));
            return 0;
        }
    }
}
