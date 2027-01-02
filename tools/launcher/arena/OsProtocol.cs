// SPDX-License-Identifier: GPL-3.0-or-later
// (os-light) The hand-off from OpenSmash Ultimate's launcher: its "Ranked" card downloads SSBU-Arena.exe and runs
//   SSBU-Arena.exe --setup-from-opensmash "<OpenSmash folder>" [--no-ui] [--status-file F] [--install-dir D] [--jobs N]
//                  [--cleanup A|none] [--priority low|idle|normal] [--shortcuts] [--dry-run]
//   SSBU-Arena.exe --os-status
//   SSBU-Arena.exe --play-ranked [--ticket-stdin]
// (os-protocol-v2) protocol 2 adds, all without a window (lines with "v":2; OsPlay.cs, OsSettings.cs, OsActions.cs):
//   SSBU-Arena.exe --play [--ticket-stdin] [--offline] [--allow-original-menu]     PLAY without Arena's window
//   SSBU-Arena.exe --settings-get | --settings-set                                  the settings' schema and values / a change (stdin)
//   SSBU-Arena.exe --action repair-files|repair-code|prepare-shaders|delete-shaders|make-stages|install-codecs [--full]
//   SSBU-Arena.exe --uninstall [--keep-saves] [--dry-run]
//   SSBU-Arena.exe --page <page> --opensmash [--ticket-stdin]                       one page of Arena's window (App.xaml.cs)
// This file holds what has no side effects (arguments, exit codes, the JSON lines, the progress and its estimate, the disk
// rule, the lobby ticket's shape), so tools/launcher/arena_tests checks it without a window. The setup itself is OsSetup.cs,
// the ticket hand-over Handoff.cs, the automatic PLAY MainWindow.PlayRanked.cs. The contract for OpenSmash's side:
// ARENA_HANDOFF_CONTRACT.md (kept with OpenSmash's launcher).
// Progress: one JSON object per line on stdout (ASCII only: anything else as \uXXXX), and with --status-file the last one in
// that file (written whole, then renamed over it). Every object has "v" (this protocol's version) and "ev".
using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

namespace Arena
{
    /// <summary>the exit codes of the hand-off (also "code" and "error" of the last JSON line)</summary>
    public enum OsCode
    {
        Ok = 0,
        BadArguments = 2,
        Busy = 3,                    // another hand-off setup runs, or SSBU Arena's launcher is open
        GameRunning = 4,             // the game of this install is running: its files cannot be replaced
        OpenSmashNotFound = 10,      // the folder is not an OpenSmash Ultimate install, or its game data is not set up
        GameFilesInvalid = 11,       // OpenSmash's game data cannot be shared (modded, encrypted, incomplete, wrong bytes)
        GameVersionUnsupported = 12, // its game update is not the one SSBU Arena handles (13.0.5)
        DiskSpace = 13,
        InstallDirInvalid = 14,
        OpenSmashDataDamaged = 15,   // (fix/0281) OpenSmash's game data is damaged (data.arc not the build's own; its own list of blocks it
                                     // could not confirm): a new dump in OpenSmash, or the player's own game files (action opensmash_files)
        DownloadFailed = 20,         // GitHub did not answer, or a file did not match its SHA-256
        ToolsFailed = 21,            // the private Python could not be prepared
        InstallFailed = 30,          // scripts/install.py stopped before the build
        BuildFailed = 31,            // scripts/setup.py stopped (lift, compile, link, self-tests)
        NotInstalled = 40,           // --play-ranked / --os-status: no built SSBU Arena here
        LaunchFailed = 41,
        // (os-protocol-v2) what --play meets where Arena's window shows a dialog; the line's "action" says what fixes it
        OnlineSettings = 50,         // the online settings are not usable (Arena's window: "Online settings")
        GameFiles = 51,              // game files missing or changed ("The game is not ready"): --action repair-files
        Codecs = 52,                 // the opening movie's video codecs are missing: --action install-codecs
        ArenaMenu = 53,              // Arena's menu files are missing: --action repair-files (or --play --allow-original-menu)
        GameCode = 54,               // the game DLL was not built from this version's sources: --action repair-code
        SharedData = 55,             // OpenSmash's game files cannot be used any more (moved, changed): --setup-from-opensmash
        UpdateNeeded = 57,           // online with a game older than the launcher (an update that stopped): --setup-from-opensmash
        BenchmarkRequired = 58,      // online without a passing 60 FPS benchmark for the current settings: --action benchmark
        NoPass = 56,                 // online without a usable lobby ticket: a fresh one, then --play again
        NotSupported = 60,           // Wine / Proton / CrossOver
        Internal = 70,
    }

    public enum OsMode { None, Setup, PlayRanked, Status, Play, SettingsGet, SettingsSet, Action, Uninstall }

    /// <summary>the command line of the hand-off</summary>
    public sealed class OsArgs
    {
        public OsMode Mode;
        public string OpenSmash, InstallDir, StatusFile, Error;
        public bool NoUi, DryRun, Child, Shortcuts, TicketStdin;
        public bool Offline, AllowOriginalMenu, KeepSaves, Full;      // (os-protocol-v2) --play / --uninstall / --action options
        public string ActionName;                                        // (os-protocol-v2) --action <name>
        public int Jobs;
        public string Cleanup = "A";             // A = the lifted C removed after the build (scripts/setup.py GEN_POLICY); none
        public string Priority = "low";          // low = below normal (the player keeps playing), idle, normal

        static readonly HashSet<string> Flags = new HashSet<string> { "--no-ui", "--quiet", "--dry-run", "--os-child", "--shortcuts", "--ticket-stdin",
                                                                      "--offline", "--allow-original-menu", "--keep-saves", "--full" };
        static readonly HashSet<string> Valued = new HashSet<string> { "--setup-from-opensmash", "--install-dir", "--status-file", "--jobs", "--cleanup", "--priority", "--action" };
        /// <summary>(os-protocol-v2) the commands without a value, and their mode</summary>
        static readonly Dictionary<string, OsMode> Plain = new Dictionary<string, OsMode> {
            { "--play-ranked", OsMode.PlayRanked }, { "--os-status", OsMode.Status }, { "--play", OsMode.Play }, { "--settings-get", OsMode.SettingsGet },
            { "--settings-set", OsMode.SettingsSet }, { "--uninstall", OsMode.Uninstall } };

        /// <summary>Mode None when none of the hand-off's commands is there (the launcher's own arguments are not looked at);
        /// Error set when a hand-off command is there but something is wrong</summary>
        public static OsArgs Parse(string[] args)
        {
            var a = new OsArgs();
            args = args ?? new string[0];
            bool setup = args.Contains("--setup-from-opensmash"), action = args.Contains("--action");
            var plain = Plain.Where(kv => args.Contains(kv.Key)).Select(kv => kv.Value).ToList();
            int n = (setup ? 1 : 0) + (action ? 1 : 0) + plain.Count;
            if (n == 0) return a;
            a.NoUi = args.Contains("--no-ui") || args.Contains("--quiet");      // (also when something else is wrong: no message box then)
            a.Child = args.Contains("--os-child");
            if (n > 1) { a.Mode = setup ? OsMode.Setup : OsMode.Status; a.Error = "one command at a time: --setup-from-opensmash, --play-ranked, --os-status, --play, --settings-get, --settings-set, --action, --uninstall"; return a; }
            a.Mode = setup ? OsMode.Setup : action ? OsMode.Action : plain[0];
            for (int i = 0; i < args.Length; i++)
            {
                string k = args[i];
                if (Plain.ContainsKey(k)) continue;
                if ((a.Mode == OsMode.PlayRanked || a.Mode == OsMode.Play) && (k == "--updated" || k == "--moved")) continue;      // (the launcher's own, after its self-update)
                if (Flags.Contains(k))
                {
                    if (k == "--no-ui" || k == "--quiet") a.NoUi = true;
                    else if (k == "--dry-run") a.DryRun = true;
                    else if (k == "--os-child") a.Child = true;
                    else if (k == "--shortcuts") a.Shortcuts = true;
                    else if (k == "--ticket-stdin") a.TicketStdin = true;
                    else if (k == "--offline") a.Offline = true;
                    else if (k == "--allow-original-menu") a.AllowOriginalMenu = true;
                    else if (k == "--keep-saves") a.KeepSaves = true;
                    else if (k == "--full") a.Full = true;
                    continue;
                }
                if (Valued.Contains(k))
                {
                    if (i + 1 >= args.Length || args[i + 1].StartsWith("--")) { a.Error = k + " needs a value"; return a; }
                    string v = args[++i].Trim().Trim('"');
                    switch (k)
                    {
                        case "--setup-from-opensmash": a.OpenSmash = v; break;
                        case "--install-dir": a.InstallDir = v; break;
                        case "--action":
                            if (!OsProtocol.Actions.Contains(v)) { a.Error = "--action: one of " + string.Join(", ", OsProtocol.Actions); return a; }
                            a.ActionName = v;
                            break;
                        case "--status-file": a.StatusFile = v; break;
                        case "--jobs":
                            if (!int.TryParse(v, NumberStyles.Integer, CultureInfo.InvariantCulture, out a.Jobs) || a.Jobs < 1 || a.Jobs > 64) { a.Error = "--jobs: a number from 1 to 64"; return a; }
                            break;
                        case "--cleanup":
                            if (v.Equals("A", StringComparison.OrdinalIgnoreCase)) a.Cleanup = "A";
                            else if (v.Equals("none", StringComparison.OrdinalIgnoreCase)) a.Cleanup = "none";
                            else { a.Error = "--cleanup: A or none"; return a; }
                            break;
                        case "--priority":
                            v = v.ToLowerInvariant();
                            if (v != "low" && v != "idle" && v != "normal") { a.Error = "--priority: low, idle or normal"; return a; }
                            a.Priority = v;
                            break;
                    }
                    continue;
                }
                if (k.StartsWith("--")) { a.Error = "unknown option " + k; return a; }
                a.Error = "unexpected argument " + k;      // (a path with spaces not in quotes)
                return a;
            }
            if (a.Mode == OsMode.Setup && string.IsNullOrWhiteSpace(a.OpenSmash)) a.Error = "--setup-from-opensmash needs OpenSmash Ultimate's folder";
            if (a.Mode != OsMode.Setup && (a.OpenSmash != null || a.InstallDir != null || a.Jobs > 0)) a.Error = "--install-dir and --jobs go with --setup-from-opensmash";
            if (a.Mode != OsMode.PlayRanked && a.Mode != OsMode.Play && a.TicketStdin) a.Error = "--ticket-stdin goes with --play-ranked or --play";
            if (a.Mode != OsMode.Play && (a.Offline || a.AllowOriginalMenu)) a.Error = "--offline and --allow-original-menu go with --play";
            if (a.Mode != OsMode.Uninstall && a.KeepSaves) a.Error = "--keep-saves goes with --uninstall";
            if (a.Mode != OsMode.Action && a.Full) a.Error = "--full goes with --action";
            return a;
        }

        /// <summary>the arguments again (a copy of the exe in the install folder runs with them)</summary>
        public List<string> ToArgs()
        {
            var l = new List<string>();
            if (Mode == OsMode.Setup) { l.Add("--setup-from-opensmash"); l.Add(OpenSmash); }
            if (Mode == OsMode.PlayRanked) l.Add("--play-ranked");
            if (Mode == OsMode.Status) l.Add("--os-status");
            if (InstallDir != null) { l.Add("--install-dir"); l.Add(InstallDir); }
            if (StatusFile != null) { l.Add("--status-file"); l.Add(StatusFile); }
            if (Jobs > 0) { l.Add("--jobs"); l.Add(Jobs.ToString(CultureInfo.InvariantCulture)); }
            if (Mode == OsMode.Setup) { l.Add("--cleanup"); l.Add(Cleanup); l.Add("--priority"); l.Add(Priority); }
            if (NoUi) l.Add("--no-ui");
            if (DryRun) l.Add("--dry-run");
            if (Shortcuts) l.Add("--shortcuts");
            if (TicketStdin) l.Add("--ticket-stdin");
            if (Child) l.Add("--os-child");
            return l;
        }
    }

    public static class OsProtocol
    {
        public const int Version = 1;
        /// <summary>(os-protocol-v2) the hand-off protocol this exe speaks (--os-status "protocol"), and the oldest one it still answers
        /// (every v1 command and line is unchanged). The release's arena-release.json carries both (scripts/arena_release.py).</summary>
        public const int Protocol = 2, MinProtocol = 1;
        /// <summary>(os-protocol-v2) the commands of this exe (--os-status "commands")</summary>
        public static readonly string[] Commands = { "setup-from-opensmash", "os-status", "play-ranked", "play", "settings-get", "settings-set", "action", "page", "uninstall" };
        /// <summary>(os-protocol-v2) --action names</summary>
        public static readonly string[] Actions = { "repair-files", "repair-code", "prepare-shaders", "delete-shaders", "make-stages", "install-codecs", "benchmark" };

        static readonly Dictionary<OsCode, string> Names = new Dictionary<OsCode, string>
        {
            { OsCode.Ok, "ok" }, { OsCode.BadArguments, "bad_arguments" }, { OsCode.Busy, "busy" }, { OsCode.GameRunning, "game_running" },
            { OsCode.OpenSmashNotFound, "opensmash_not_found" }, { OsCode.GameFilesInvalid, "game_files_invalid" },
            { OsCode.GameVersionUnsupported, "game_version_unsupported" }, { OsCode.DiskSpace, "disk_space" },
            { OsCode.InstallDirInvalid, "install_dir_invalid" }, { OsCode.OpenSmashDataDamaged, "opensmash_data_damaged" }, { OsCode.DownloadFailed, "download_failed" }, { OsCode.ToolsFailed, "tools_failed" },
            { OsCode.InstallFailed, "install_failed" }, { OsCode.BuildFailed, "build_failed" }, { OsCode.NotInstalled, "not_installed" },
            { OsCode.LaunchFailed, "launch_failed" }, { OsCode.NotSupported, "not_supported" }, { OsCode.Internal, "internal_error" },
            { OsCode.OnlineSettings, "online_settings" }, { OsCode.GameFiles, "game_files" }, { OsCode.Codecs, "codecs" }, { OsCode.ArenaMenu, "arena_menu" },
            { OsCode.GameCode, "game_code" }, { OsCode.SharedData, "shared_data" }, { OsCode.UpdateNeeded, "update_needed" }, { OsCode.BenchmarkRequired, "benchmark_required" }, { OsCode.NoPass, "no_pass" },
        };

        /// <summary>(os-protocol-v2) what fixes an error of --play: an --action name, "settings" (the settings: --settings-get / --page
        /// settings:online), "setup" (--setup-from-opensmash), "ticket" (a fresh lobby ticket, then --play again), or null</summary>
        public static string ActionFor(OsCode c)
        {
            switch (c)
            {
                case OsCode.OnlineSettings: return "settings";
                case OsCode.GameFiles: return "repair-files";
                case OsCode.Codecs: return "install-codecs";
                case OsCode.ArenaMenu: return "repair-files";
                case OsCode.GameCode: return "repair-code";
                case OsCode.SharedData: case OsCode.UpdateNeeded: return "setup";
                case OsCode.BenchmarkRequired: return "benchmark";
                case OsCode.NoPass: return "ticket";
                case OsCode.NotInstalled: return "setup";
                case OsCode.OpenSmashDataDamaged: return "opensmash_files";      // (fix/0281) OpenSmash's own: dump again / check its files, or own files
                case OsCode.GameRunning: return null;
                default: return null;
            }
        }

        public static string Name(OsCode c) => Names.TryGetValue(c, out var n) ? n : "internal_error";
        public static IEnumerable<OsCode> AllCodes => Names.Keys;

        /// <summary>an event: {"v":1,"ev":ev, then the pairs in order}</summary>
        public static Dictionary<string, object> Event(string ev, params object[] kv)
        {
            var d = new Dictionary<string, object> { { "v", Version }, { "ev", ev } };
            for (int i = 0; i + 1 < kv.Length; i += 2) d[(string)kv[i]] = kv[i + 1];
            return d;
        }

        /// <summary>(os-protocol-v2) an event of the v2 commands: {"v":2,"ev":ev, then the pairs in order}</summary>
        public static Dictionary<string, object> Event2(string ev, params object[] kv)
        {
            var d = Event(ev, kv);
            d["v"] = Protocol;
            return d;
        }

        /// <summary>(os-protocol-v2) the last line of a failed v2 command: as Error, "v":2, and "action" when something fixes it</summary>
        public static Dictionary<string, object> Error2(OsCode c, string msg, params object[] kv)
        {
            var d = Error(c, msg);
            d["v"] = Protocol;
            string act = ActionFor(c);
            if (act != null) d["action"] = act;
            for (int i = 0; i + 1 < kv.Length; i += 2) d[(string)kv[i]] = kv[i + 1];
            return d;
        }

        /// <summary>the last line of a failed run</summary>
        public static Dictionary<string, object> Error(OsCode c, string msg, params object[] kv)
        {
            var d = Event("error", "ok", false, "code", (int)c, "error", Name(c), "msg", msg ?? "");
            for (int i = 0; i + 1 < kv.Length; i += 2) d[(string)kv[i]] = kv[i + 1];
            return d;
        }

        /// <summary>one line of JSON, ASCII only (non-ASCII characters of paths and names as \uXXXX: the console code page of the
        /// reading side does not matter), keys in the order given</summary>
        public static string Json(object o)
        {
            var sb = new StringBuilder();
            Write(sb, o);
            return sb.ToString();
        }

        static void Write(StringBuilder sb, object o)
        {
            switch (o)
            {
                case null: sb.Append("null"); return;
                case string s: Str(sb, s); return;
                case bool b: sb.Append(b ? "true" : "false"); return;
                case int i: sb.Append(i.ToString(CultureInfo.InvariantCulture)); return;
                case long l: sb.Append(l.ToString(CultureInfo.InvariantCulture)); return;
                case double d:
                    if (double.IsNaN(d) || double.IsInfinity(d)) sb.Append("null");
                    else sb.Append(Math.Round(d, 3).ToString("0.###", CultureInfo.InvariantCulture));
                    return;
                case IDictionary<string, object> m:
                    sb.Append('{');
                    bool first = true;
                    foreach (var kv in m) { if (!first) sb.Append(','); first = false; Str(sb, kv.Key); sb.Append(':'); Write(sb, kv.Value); }
                    sb.Append('}');
                    return;
                case IEnumerable e:
                    sb.Append('[');
                    bool f2 = true;
                    foreach (var x in e) { if (!f2) sb.Append(','); f2 = false; Write(sb, x); }
                    sb.Append(']');
                    return;
                default: Str(sb, Convert.ToString(o, CultureInfo.InvariantCulture)); return;
            }
        }

        static void Str(StringBuilder sb, string s)
        {
            sb.Append('"');
            foreach (char c in s)
            {
                if (c == '"') sb.Append("\\\"");
                else if (c == '\\') sb.Append("\\\\");
                else if (c == '\n') sb.Append("\\n");
                else if (c == '\r') sb.Append("\\r");
                else if (c == '\t') sb.Append("\\t");
                else if (c < 0x20 || c > 0x7e) sb.Append("\\u").Append(((int)c).ToString("x4"));
                else sb.Append(c);
            }
            sb.Append('"');
        }

        /// <summary>install.py's step ids: setup.py's (the build) and the ones after it</summary>
        public static readonly string[] BuildSteps = { "deps", "stage", "convert", "modules", "tables", "lift", "sdk", "compile", "nro", "link", "rollback", "check" };
        static readonly string[] FinishSteps = { "menu", "files", "shortcuts", "unblock" };

        /// <summary>the phase OpenSmash's card shows for one of install.py's steps: install, build or finish</summary>
        public static string PhaseOf(string step) => BuildSteps.Contains(step) ? "build" : FinishSteps.Contains(step) ? "finish" : "install";

        /// <summary>the exit code for install.py's last error: the build's steps -> BuildFailed; a PC check that found too little
        /// disk -> DiskSpace; anything else -> InstallFailed</summary>
        /// <summary>(fix/0281) as below; install.py's error action "opensmash_data_damaged" (scripts/shared_gamedata.py Damaged) -> 15</summary>
        public static OsCode InstallError(string failedStep, string msg, string action) =>
            action == DamagedAction ? OsCode.OpenSmashDataDamaged : InstallError(failedStep, msg);

        public const string DamagedAction = "opensmash_data_damaged";
        static readonly string[] DamagedKeys = { "opensmash", "game_version", "sha256", "expected_sha256", "unverified_blocks", "unverified_list", "missing" };

        /// <summary>(fix/0281) the details of OpenSmash's damaged game data in install.py's error line (or the relink's "damaged"), as
        /// key / value pairs for the error line of 15; only the known keys</summary>
        public static object[] DamagedFields(IDictionary<string, object> ev)
        {
            var kv = new List<object>();
            if (ev != null)
                foreach (var k in DamagedKeys)
                    if (ev.TryGetValue(k, out var v)) { kv.Add(k); kv.Add(v); }
            return kv.ToArray();
        }

        public static OsCode InstallError(string failedStep, string msg)
        {
            if (failedStep != null && BuildSteps.Contains(failedStep)) return OsCode.BuildFailed;
            string m = msg ?? "";
            if (m.IndexOf("Disk", StringComparison.Ordinal) >= 0 && (m.IndexOf("free", StringComparison.OrdinalIgnoreCase) >= 0 || m.IndexOf("space", StringComparison.OrdinalIgnoreCase) >= 0 || m.IndexOf(" GB", StringComparison.Ordinal) >= 0))
                return OsCode.DiskSpace;
            if (m.StartsWith("the build stopped", StringComparison.Ordinal)) return OsCode.BuildFailed;
            return OsCode.InstallFailed;
        }
    }

    /// <summary>(os-light) free space wanted on the install folder's drive before anything is written. Measured peak of a light
    /// install (shared game data, os-light-fast, 12 jobs, 03/12): 5.9 GB of the install folder (the lifted C is written
    /// compressed and each unit is removed once compiled); 3.2 GB after cleanup level A, plus the graphics cache that grows while
    /// playing. 9 GB leaves room for PCs with more compile jobs (more units at once) and for what other programs write
    /// meanwhile. An install already built needs only the update's share; one whose C was removed may lift it again (written
    /// compressed: about 1 GB, and the -O0 units it compiles again). SSBU_ARENA_OS_NEED_GB overrides it (tests).</summary>
    public static class OsDisk
    {
        public const double FreshGb = 9.0, BuiltGb = 3.0, BuiltRelinkGb = 6.0;

        public static double NeedGb(bool built, bool genRemoved, string overrideGb = null)
        {
            if (!string.IsNullOrWhiteSpace(overrideGb) && double.TryParse(overrideGb.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out var g) && g >= 0) return g;
            if (!built) return FreshGb;
            return genRemoved ? BuiltRelinkGb : BuiltGb;
        }
    }

    /// <summary>(os-light) the progress of install.py's run as one percentage of the whole hand-off and an estimate of the time
    /// left. The steps' expected seconds come from install.py's plan (est_s); a step's own progress (done / total) refines its
    /// share; the estimate follows how fast the finished steps went against their expectation (between 0.3 and 4 times).</summary>
    public sealed class OsProgress
    {
        public const double InstallFrom = 10, InstallTo = 99;      // the share of the whole run that is install.py's
        readonly List<string> ids = new List<string>();
        readonly Dictionary<string, double> est = new Dictionary<string, double>();
        readonly HashSet<string> finished = new HashSet<string>();
        double estDone, realDone;                                   // seconds expected / taken by the steps that really ran
        public string Current, Title;
        double frac, curStarted, curFracAt;
        bool curReal;
        readonly Dictionary<string, string> titles = new Dictionary<string, string>();

        public void Plan(IEnumerable<Tuple<string, string, double>> steps)
        {
            foreach (var s in steps)
            {
                if (est.ContainsKey(s.Item1)) continue;
                ids.Add(s.Item1); est[s.Item1] = Math.Max(0.5, s.Item3); titles[s.Item1] = s.Item2;
            }
        }

        public string TitleOf(string id) => titles.TryGetValue(id, out var t) ? t : id;

        /// <summary>a step event of install.py: start / done / skip / fail / dry; secs: what it took; now: seconds since the start</summary>
        public void Step(string id, string state, double secs, double now)
        {
            if (!est.ContainsKey(id)) { ids.Add(id); est[id] = 1; }
            if (state == "start") { Current = id; Title = TitleOf(id); frac = 0; curStarted = now; curReal = false; return; }
            if (state == "skip" || state == "dry") est[id] = 0.01;      // nothing to do (done earlier): no share of the bar, the others' grow
            if (finished.Add(id) && state == "done" && est[id] >= 20 && secs > 0) { estDone += est[id]; realDone += secs; }
            if (Current == id) { Current = null; frac = 0; }
        }

        /// <summary>a progress event: done of total (real counts when est is false, else seconds against the expectation)</summary>
        public void Progress(string id, double done, double total, bool estimated, double now)
        {
            if (total <= 0) return;
            if (Current != id) { Current = id; Title = TitleOf(id); curStarted = now; }
            frac = Math.Max(0, Math.Min(1, done / total));
            curReal = !estimated;
            curFracAt = now;
        }

        double Total => ids.Sum(i => est[i]);
        double Finished => ids.Where(finished.Contains).Sum(i => est[i]);
        double CurEst => Current != null && est.ContainsKey(Current) && !finished.Contains(Current) ? est[Current] : 0;

        /// <summary>0..100 for the whole hand-off</summary>
        public double Percent
        {
            get
            {
                double t = Total;
                if (t <= 0) return InstallFrom;
                double f = Math.Min(1, (Finished + frac * CurEst) / t);
                return Math.Round(InstallFrom + (InstallTo - InstallFrom) * f, 1);
            }
        }

        /// <summary>the seconds left, or null when nothing ran long enough to tell</summary>
        public double? EtaSeconds(double now)
        {
            double speed = estDone >= 30 ? Math.Max(0.3, Math.Min(4, realDone / estDone)) : 1;
            double rest = ids.Where(i => !finished.Contains(i) && i != Current).Sum(i => est[i]) * speed;
            double cur = 0;
            if (Current != null && !finished.Contains(Current))
            {
                double elapsed = Math.Max(0, now - curStarted);
                if (curReal && frac >= 0.03) cur = elapsed * (1 - frac) / frac;      // the step's own count: its own pace
                else cur = Math.Max(0, CurEst * speed - elapsed);
            }
            double eta = rest + cur;
            if (estDone < 30 && !(curReal && frac >= 0.03) && now < 20) return null;     // the first seconds: no basis yet
            return Math.Round(eta);
        }
    }

    /// <summary>a lobby ticket as public.lobby_ticket makes it: "&lt;user id&gt;|&lt;name&gt;|&lt;expiry&gt;[|&lt;issued at&gt;][|d=&lt;Discord id&gt;][|key=value...]
    /// .&lt;HMAC-SHA256 hex&gt;" (unix seconds). (fix/ticket-fields-0282) Since 18/11 an account linked to Discord gets "|d=&lt;id&gt;" after the
    /// issue time: any field after the expiry that is not a number is skipped here (as rb_lobby and ssbu_relay.ticket_fields do), and
    /// the ticket is always kept and passed on WHOLE (the HMAC covers every field). Only its shape and times are checked here; the
    /// signature is the lobby's to check. Never logged.</summary>
    public sealed class TicketInfo
    {
        public string Uid, Name;
        public long Expiry, Issued;
        public const int MaxLength = 512, MaxFields = 8;

        public static TicketInfo Parse(string t, out string why)
        {
            why = null;
            t = (t ?? "").Trim();
            if (t.Length == 0) { why = "empty"; return null; }
            if (t.Length > MaxLength) { why = "too long"; return null; }
            int dot = t.LastIndexOf('.');
            if (dot <= 0 || t.Length - dot - 1 != 64 || !t.Substring(dot + 1).All(c => (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            { why = "no signature"; return null; }
            var p = t.Substring(0, dot).Split('|');
            if (p.Length < 3 || p.Length > MaxFields) { why = "not a lobby ticket"; return null; }
            if (p[0].Length < 8 || p[0].Length > 64 || !p[0].All(c => char.IsLetterOrDigit(c) || c == '-')) { why = "bad user id"; return null; }
            if (p[1].Trim().Length == 0 || p[1].Length > 64 || p[1].Any(char.IsControl)) { why = "bad name"; return null; }
            if (!long.TryParse(p[2], NumberStyles.Integer, CultureInfo.InvariantCulture, out long exp)) { why = "bad expiry"; return null; }
            long iat = 0;
            for (int i = 3; i < p.Length; i++)
            {
                if (p[i].Length == 0 || p[i].Length > 128 || p[i].Any(c => char.IsControl(c) || char.IsWhiteSpace(c))) { why = "bad field " + i; return null; }
                if (i == 3 && p[i].All(c => c >= '0' && c <= '9'))
                {
                    if (!long.TryParse(p[i], NumberStyles.Integer, CultureInfo.InvariantCulture, out iat)) { why = "bad issue time"; return null; }
                }
                else if (p[i].IndexOf('=') <= 0) { why = i == 3 ? "bad issue time" : "bad field " + i; return null; }      // extras are key=value
            }
            return new TicketInfo { Uid = p[0], Name = p[1], Expiry = exp, Issued = iat };
        }

        /// <summary>when to ask for the next pass: at half the life of this one (without the issue time: 8 hours), at least 1 minute,
        /// and 2 minutes before it expires at the latest; a ticket of another shape: 10 minutes (Core.TicketRenewAfter)</summary>
        public static TimeSpan RenewAfter(string ticket, long now)
        {
            var ti = Parse(ticket, out _);
            if (ti == null) return TimeSpan.FromMinutes(10);
            long exp = ti.Expiry, iat = ti.Issued != 0 ? ti.Issued : exp - 8 * 3600;
            long at = Math.Min(iat + (exp - iat) / 2, exp - 120) - now;
            return TimeSpan.FromSeconds(Math.Max(60, at));
        }

        /// <summary>(0.2.37) any online pass in a text (a log, a crash report) becomes "&lt;pass&gt;", extra fields (|d=...) included
        /// (CrashReport.Clean)</summary>
        public static string Scrub(string text) =>
            text == null ? null : Regex.Replace(text, @"[0-9a-fA-F-]{36}\|[^|\r\n]{1,64}\|\d+(\|[^|\s]{1,128}){0,6}\.[0-9a-fA-F]{64}", "<pass>");

        /// <summary>usable now: at least minLeft seconds before it expires, and not issued in the future (beyond a clock skew)</summary>
        public bool Usable(long now, long minLeft = 120, long skew = 300) => Expiry - now >= minLeft && (Issued == 0 || Issued <= now + skew);

        /// <summary>the lobby takes a NEW game only with a ticket issued in the last 2 hours (rb_lobby ticket_new_session_max_age)</summary>
        public bool FreshForNewGame(long now, long maxAge = 7200) => Issued == 0 ? Expiry - now > 8 * 3600 - maxAge : now - Issued <= maxAge;
    }

    /// <summary>(os-protocol-v2) one line OpenSmash writes on the standard input of --play / --play-ranked (--ticket-stdin). A line
    /// that does not start with "{" is a lobby ticket (as in protocol 1). Otherwise one JSON object:
    ///   {"cmd":"ticket","t":"..."}            the same as the bare line
    ///   {"cmd":"mastery","lines":["mario 1234", ...]}   the player's mastery points, read by OpenSmash with its own session
    ///                                          (my_opensmash_mastery / my_ranked), for build\cache\mastery.txt (Mastery.cs's format)
    ///   {"cmd":"avatar","name":"mario"}        the account's picture (a fighter key or icon_N): the game's profile icon in the save
    /// Anything else is ignored. Nothing of a line is ever logged (a ticket may be in it).</summary>
    public sealed class PipeCommand
    {
        public string Kind;             // ticket | mastery | avatar | unknown | bad
        public string Ticket, Avatar, Why;
        public List<string> Lines;
        public int Dropped;             // mastery lines refused (shape)
        public const int MaxLines = 2000;

        static PipeCommand Bad(string why) => new PipeCommand { Kind = "bad", Why = why };

        public static PipeCommand Parse(string line)
        {
            line = (line ?? "").Trim();
            if (line.Length == 0) return Bad("empty");
            if (!line.StartsWith("{")) return new PipeCommand { Kind = "ticket", Ticket = line };
            Dictionary<string, object> d;
            try { d = new JavaScriptSerializer { MaxJsonLength = 1 << 20 }.Deserialize<Dictionary<string, object>>(line); }
            catch { return Bad("not a JSON object"); }
            if (d == null) return Bad("not a JSON object");
            string cmd = d.TryGetValue("cmd", out var c) ? c as string : null;
            switch (cmd)
            {
                case "ticket":
                    return d.TryGetValue("t", out var t) && t is string ts && ts.Trim().Length > 0 ? new PipeCommand { Kind = "ticket", Ticket = ts.Trim() } : Bad("ticket without \"t\"");
                case "mastery":
                    {
                        if (!d.TryGetValue("lines", out var l) || !(l is System.Collections.IEnumerable list) || l is string) return Bad("mastery without \"lines\"");
                        var pc = new PipeCommand { Kind = "mastery", Lines = new List<string>() };
                        foreach (var x in list)
                        {
                            string s = (x as string)?.Trim();
                            if (s != null && MasteryLineOk(s) && pc.Lines.Count < MaxLines) pc.Lines.Add(s); else pc.Dropped++;
                        }
                        return pc;
                    }
                case "avatar":
                    {
                        string n = d.TryGetValue("name", out var a) ? (a as string)?.Trim() : null;
                        return n != null && AvatarOk(n) ? new PipeCommand { Kind = "avatar", Avatar = n } : Bad("avatar: not a fighter key or icon_<n>");
                    }
                default:
                    return new PipeCommand { Kind = "unknown", Why = cmd == null ? "no \"cmd\"" : "unknown cmd" };
            }
        }

        /// <summary>a line of mastery.txt as the game reads it (runtime/online_mastery.c): "&lt;key&gt; &lt;values...&gt;", printable ASCII</summary>
        public static bool MasteryLineOk(string l) =>
            l.Length > 0 && l.Length <= 200 && l.All(ch => ch >= 0x20 && ch < 0x7f) && Regex.IsMatch(l, @"^[a-z][a-z0-9_]{0,22}( [^ ]+){1,16}$");

        /// <summary>a fighter key (avatars\icons.txt) or icon_&lt;number&gt; (Core.ProfileIconOf)</summary>
        public static bool AvatarOk(string n) => Regex.IsMatch(n ?? "", @"^[a-z0-9_]{1,32}$");
    }

    /// <summary>(fix/0281) what a run of scripts\install.py on an install that already exists keeps of OpenSmash Ultimate (Arena's
    /// window: Check and repair, Repair the game code, Run the setup again, Resume; the game update; --action). 0.2.80's window passed
    /// neither: on a light install install.py's "Find your game files" took another dump it found on the PC (13.0.4: the shared 13.0.5
    /// install was moved to it and rebuilt in full) and its last step pointed the Desktop and Start menu shortcuts at that install.</summary>
    public static class OsKeep
    {
        /// <summary>install.py --shared-data: the choice made for this run when there is one ("off", "auto", a folder); else, on the install
        /// itself while it reads OpenSmash's game data through the link, the OpenSmash folder the link was made from, when that is
        /// still an OpenSmash install; else null (install.py's own rule)</summary>
        public static string Shared(string chosen, bool sameInstall, bool readsLink, string linkedFrom, Func<string, bool> isOpenSmash) =>
            chosen ?? (sameInstall && readsLink && !string.IsNullOrEmpty(linkedFrom) && isOpenSmash(linkedFrom) ? linkedFrom : null);

        /// <summary>install.py --no-shortcuts: on an install that OpenSmash's launcher set up (its build\logs\os_setup.log). Its shortcuts
        /// are OpenSmash's to make (--setup-from-opensmash makes none unless asked), and the Desktop's "SSBU Arena" may be another install
        /// of the player's. An install set up from Arena's own window keeps 0.2.80's behaviour (its shortcuts made again).</summary>
        public static bool NoShortcuts(bool sameInstall, bool madeByOpenSmash) => sameInstall && madeByOpenSmash;
    }

    /// <summary>(fix/0281) small rules of the launcher kept here, where tools/launcher/arena_tests checks them</summary>
    public static class OsRules
    {
        /// <summary>the sources here (their launcher's version) are older than this launcher; unknown: no</summary>
        public static bool Behind(string sources, Version launcher) =>
            Version.TryParse(sources, out var v) && new Version(v.Major, v.Minor, Math.Max(v.Build, 0)) < new Version(launcher.Major, launcher.Minor, Math.Max(launcher.Build, 0));

        /// <summary>the text of 3 busy for what holds SSBU Arena: another --play, a setup, a page of the window, else the launcher.
        /// The caller passes the locks other than its own (--play's own Play mutex made "already being played from another --play"
        /// the text of every busy, also with only the launcher's window open)</summary>
        public static string BusyText(bool play, bool setup, bool page) =>
            play ? "SSBU Arena is being played right now (started from OpenSmash Ultimate): wait for its game to close, then try again"
            : setup ? "an SSBU Arena setup is running: wait for it to end, then try again"
            : page ? "a page of SSBU Arena's window is open: close it, then try again"
            : "SSBU Arena's launcher is open: close it (also from the notification area), then try again";

        /// <summary>(fix/uninstall-0281) --play after the shared game data was linked again: ok (Ok), damaged (15, SharedData.LastDamage
        /// set by Relink: shared_gamedata.py Damaged), else 55 shared_data while a problem is left. 0.2.81's first candidates wrote
        /// LastDamage and never read it: 55 action "setup", whose setup then answered 15 after minutes of checks.</summary>
        public static OsCode PlayRelinkCode(bool relinked, string still, bool damaged) =>
            !relinked && damaged ? OsCode.OpenSmashDataDamaged : still != null ? OsCode.SharedData : OsCode.Ok;

        /// <summary>(fix/uninstall-0281) --page ... --opensmash: the text of 3 busy, or null when the page may open. pageHeld: this page took
        /// the page lock (false: another page is open); play / setup / launcher: those locks exist (a --play, a setup or --action that
        /// runs the setup, the launcher's window). A page used to open during all of them: a repair from the page and a setup ran two
        /// install.py on the same build, or two windows each wrote the settings when they closed.</summary>
        public static string PageBusy(bool pageHeld, bool play, bool setup, bool launcher) =>
            play ? BusyText(true, false, false) : setup ? BusyText(false, true, false) : !pageHeld ? BusyText(false, false, true)
            : launcher ? BusyText(false, false, false) : null;

        /// <summary>what a second launcher says when the launcher's mutex is held by OpenSmash Ultimate's --play or setup (there is no
        /// window to bring up: it used to close without a word); null: a launcher window is open, brought to the front as before</summary>
        public static string SecondLauncherText(bool play, bool setup) =>
            play ? "SSBU Arena is being played right now (started from OpenSmash Ultimate).\n\nIts window opens after the game is closed: close the game, then open SSBU Arena again."
            : setup ? "OpenSmash Ultimate is installing, updating or repairing SSBU Arena right now.\n\nOpen SSBU Arena again when it has finished (OpenSmash Ultimate shows the progress)."
            : null;

        /// <summary>the game exe's command line is one of the launcher's controller probes, not a game: the live test (--pad-live,
        /// MainWindow.PadTest.cs) or "Find controllers" (--pad-list, Core.FindPads, a moment when the page opens)</summary>
        public static bool IsPadProbeCommandLine(string cl) =>
            cl != null && System.Text.RegularExpressions.Regex.IsMatch(cl, @"(^|\s)--pad-(live|list)(\s|$)");

        /// <summary>the latest release may replace what is installed: never an older version than this launcher's (a launcher of an
        /// unpublished 0.2.81 put the sources of the published 0.2.80 back because only the commit was compared). Unknown version:
        /// as before (the commit decides).</summary>
        public static bool ReleaseNotOlder(string releaseVersion, Version current) =>
            current == null || !Version.TryParse((releaseVersion ?? "").Trim().TrimStart('v', 'V'), out var v) || Norm(v) >= Norm(current);

        static Version Norm(Version v) => new Version(v.Major, v.Minor, Math.Max(0, v.Build));
    }
}