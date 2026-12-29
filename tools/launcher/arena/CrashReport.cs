// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.18) the game crashed: the launcher sends the crash file (build\work\<exe>_crash.txt, its last entry) and the end of game.log to
// the Arena server, with the player's own session (schema: website repo, supabase/migrations/20261030120000_crash_reports.sql). Only
// when signed in and with the setting on (launcher.ini crash_reports). Before sending: the user's and the PC's names, the folders and
// any address other than the room's own (10.x) are removed. Minidumps (memory contents) are never sent.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

namespace Arena
{
    public static class CrashReport
    {
        const int MaxLog = 1024 * 1024, MaxCrash = 256 * 1024;      // bytes sent at most of each file

        /// <summary>the newest crash file changed since the game started, or null</summary>
        static string NewCrashFile(DateTime started)
        {
            try
            {
                return new DirectoryInfo(Core.Work).GetFiles("*_crash.txt").Where(f => f.LastWriteTimeUtc > started)
                       .OrderByDescending(f => f.LastWriteTimeUtc).Select(f => f.FullName).FirstOrDefault();
            }
            catch { return null; }
        }

        /// <summary>what identifies the player or the PC removed from a text</summary>
        public static string Clean(string t)
        {
            var words = new List<KeyValuePair<string, string>>();
            void Add(string w, string to) { if (!string.IsNullOrEmpty(w) && w.Length >= 3) words.Add(new KeyValuePair<string, string>(w, to)); }
            Add(Core.RomFS, "<game files>"); Add(Core.Saves, "<saves>"); Add(Core.Repo, "<install>");
            Add(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "<home>");
            Add(Environment.UserName, "<user>"); Add(Environment.MachineName, "<pc>");
            foreach (var w in words.OrderByDescending(w => w.Key.Length))
                t = Regex.Replace(t, Regex.Escape(w.Key), w.Value, RegexOptions.IgnoreCase);
            if (!string.IsNullOrEmpty(Core.Ticket)) t = t.Replace(Core.Ticket, "<pass>");
            // (0.2.37) any online pass ("<account id>|<name>|<expiry>[|<issued>][|d=<Discord id>].<HMAC>"; fix/ticket-fields-0282: with
            // its extra fields too) and any other 64-hex signature
            t = TicketInfo.Scrub(t);
            t = Regex.Replace(t, @"\b[0-9a-fA-F]{64}\b", "<signature>");
            t = Regex.Replace(t, @"\b(?!10\.)(?!0\.0\.0\.0\b)\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b", "<address>");
            return Regex.Replace(t, @"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}", "<email>");
        }

        static string Tail(string path, int max)
        {
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            {
                if (fs.Length > max) fs.Seek(-max, SeekOrigin.End);
                var b = new byte[Math.Min(fs.Length, max)];
                int n = fs.Read(b, 0, b.Length);
                return Encoding.UTF8.GetString(b, 0, n);
            }
        }

        static void Put(string name, string text)
        {
            byte[] data = Encoding.UTF8.GetBytes(text);
            var rq = (HttpWebRequest)WebRequest.Create(Account.Url + "/storage/v1/object/crashes/" + name);
            rq.Method = "POST"; rq.Timeout = 60000; rq.ContentType = "text/plain";
            rq.Headers["apikey"] = Account.Key; rq.Headers["Authorization"] = "Bearer " + Account.AccessToken();
            using (var s = rq.GetRequestStream()) s.Write(data, 0, data.Length);
            using (rq.GetResponse()) { }
        }

        /// <summary>after a game: true when a crash was found and sent. Any failure stays in launcher_update.log only.</summary>
        public static bool SendIfCrashed(DateTime started, out bool crashed)
        {
            crashed = false;
            string file = NewCrashFile(started);
            if (file == null) return false;
            crashed = true;
            if (!Core.CrashReports) { Updater.Log("crash report: off in the settings"); return false; }
            if (!Account.SignedIn) { Updater.Log("crash report: not signed in, not sent"); return false; }
            string entry;
            try
            {
                string all = Tail(file, MaxCrash);
                int i = all.LastIndexOf("=== ", StringComparison.Ordinal);
                entry = Clean(i >= 0 ? all.Substring(i) : all);
            }
            catch (Exception ex) { Updater.Log("crash report not sent: " + ex.Message); return false; }
            return Upload(entry);
        }

        /// <summary>(fix/exit-report-0279) SSBU_ARENA_EXIT_REPORT=0: as 0.2.78, a game that died without its crash handler (no
        /// work\*_crash.txt) sends nothing. Otherwise SendExitReport for an abnormal exit code (ExitCodes.Abnormal).</summary>
        public static bool ExitReportOn => Environment.GetEnvironmentVariable("SSBU_ARENA_EXIT_REPORT") != "0";
        static int exitReports;

        /// <summary>(fix/exit-report-0279) the game ended with an abnormal exit code and wrote no crash file in this run: a crash report
        /// (kind crash: the same upload, caps and cleaning as SendIfCrashed) with the exit code, its NTSTATUS name and the end of
        /// game.log. At most 3 per launcher run. True when sent.</summary>
        public static bool SendExitReport(DateTime started, int code)
        {
            Updater.Log("exit report: the game ended with exit code " + ExitCodes.Describe(code) + " and wrote no crash file");
            if (!Core.CrashReports) { Updater.Log("exit report: crash reports are off in the settings"); return false; }
            if (!Account.SignedIn) { Updater.Log("exit report: not signed in, not sent"); return false; }
            if (exitReports >= 3) { Updater.Log("exit report: 3 already sent by this launcher, not more"); return false; }
            exitReports++;
            return Upload(Clean(ExitEntry(started, code, Core.LogTail(40))));
        }

        /// <summary>(0.2.91) the player closed the game's window and the game did not end within 4 s, so its close watchdog
        /// (display.c close_watchdog) ended it: the exit code is then whatever the ending process had (0.2.90: 4 reports
        /// 0xC0000142 from one PC, each with "window closed but the game did not end within 4 s: ended now" as the log's last line).
        /// Not a crash: no report and no "The game crashed". SSBU_ARENA_EXIT_CLOSED=0: reported as before.</summary>
        public static bool ClosedByPlayer()
        {
            if (Environment.GetEnvironmentVariable("SSBU_ARENA_EXIT_CLOSED") == "0") return false;
            try
            {
                bool closed = Core.LogTail(6).Any(l => l != null && l.Contains("window closed but the game did not end within 4 s: ended now"));
                if (closed) Updater.Log("exit report: not sent: the player closed the game's window and its close watchdog ended it (SSBU_ARENA_EXIT_CLOSED=0 to send it)");
                return closed;
            }
            catch { return false; }
        }

        /// <summary>(0.2.89) SSBU_ARENA_NORB_REPORT=0: no report of a cancelled ranked match (SendNorb)</summary>
        public static bool NorbReportOn => Environment.GetEnvironmentVariable("SSBU_ARENA_NORB_REPORT") != "0";
        static int norbReports;

        /// <summary>(0.2.89, runtime rb_net.c norb_cancel) a ranked match was cancelled in this run because the rollback connection
        /// could not start: the game wrote an entry ("=== ... RANKED MATCH CANCELLED (norb) ...", the connection's state) to
        /// work\&lt;exe&gt;_norb.txt. Its newest entry and the end of game.log go to the server as a crash report does (the same upload,
        /// caps and cleaning; the report's first line says norb), so the next case brings its cause. At most 2 per launcher run; off with
        /// the crash reports setting or SSBU_ARENA_NORB_REPORT=0. True when sent. Any failure stays in launcher_update.log only.</summary>
        public static bool SendNorb(DateTime started)
        {
            string file;
            try
            {
                file = new DirectoryInfo(Core.Work).GetFiles("*_norb.txt").Where(f => f.LastWriteTimeUtc > started)
                       .OrderByDescending(f => f.LastWriteTimeUtc).Select(f => f.FullName).FirstOrDefault();
            }
            catch { return false; }
            if (file == null) return false;
            string all;
            try { all = Tail(file, MaxCrash); } catch (Exception ex) { Updater.Log("norb report not sent: " + ex.Message); return false; }
            int n = Regex.Matches(all, @"(?m)^=== ").Count;
            Updater.Log("norb report: a ranked match was cancelled in this run (the rollback connection could not start; " + n + " entr" + (n == 1 ? "y" : "ies") + " in " + Path.GetFileName(file) + ")");
            if (!NorbReportOn) { Updater.Log("norb report: off (SSBU_ARENA_NORB_REPORT=0)"); return false; }
            if (!Core.CrashReports) { Updater.Log("norb report: crash reports are off in the settings"); return false; }
            if (!Account.SignedIn) { Updater.Log("norb report: not signed in, not sent"); return false; }
            if (norbReports >= 2) { Updater.Log("norb report: 2 already sent by this launcher, not more"); return false; }
            norbReports++;
            int i = all.LastIndexOf("=== ", StringComparison.Ordinal);
            return Upload(Clean(i >= 0 ? all.Substring(i) : all));
        }

        /// <summary>(29/12) SSBU_ARENA_DESYNC_REPORT=0: no report of a match whose two games came apart (SendDesync)</summary>
        public static bool DesyncReportOn => Environment.GetEnvironmentVariable("SSBU_ARENA_DESYNC_REPORT") != "0";
        static int desyncReports;

        /// <summary>(29/12, runtime rb_net.c desync_entry) in a match of this run the two games came apart: the game wrote at once what this side
        /// had (work\&lt;exe&gt;_desync.txt). The run's entries (at most 5) and the end of game.log go to the server as a crash report does
        /// (the same upload, caps and cleaning), also when the player closed a game that stood still. At most 2 per launcher run; off with
        /// the crash reports setting or SSBU_ARENA_DESYNC_REPORT=0. True when sent.</summary>
        public static bool SendDesync(DateTime started)
        {
            string all;
            try
            {
                var file = new DirectoryInfo(Core.Work).GetFiles("*_desync.txt").Where(f => f.LastWriteTimeUtc > started).OrderByDescending(f => f.LastWriteTimeUtc).FirstOrDefault();
                if (file == null) return false;
                all = Tail(file.FullName, MaxCrash);
            }
            catch (Exception ex) { Updater.Log("desync report not sent: " + ex.Message); return false; }
            string entry = RunLogs.Entries(all, started.ToLocalTime());
            if (entry == null) return false;
            Updater.Log("desync report: in this run the two games of a match came apart");
            string no = !DesyncReportOn ? "off (SSBU_ARENA_DESYNC_REPORT=0)" : !Core.CrashReports ? "crash reports are off in the settings" : !Account.SignedIn ? "not signed in" : desyncReports >= 2 ? "2 already sent by this launcher" : null;
            if (no != null) { Updater.Log("desync report: not sent: " + no); return false; }
            desyncReports++;
            return Upload(Clean(entry));
        }

        /// <summary>the crash entry of an exit report (its first line is the report's exception)</summary>
        public static string ExitEntry(DateTime started, int code, IEnumerable<string> tail)
        {
            var sb = new StringBuilder();
            sb.Append("=== " + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", System.Globalization.CultureInfo.InvariantCulture) +
                      "  GAME ENDED WITHOUT ITS CRASH HANDLER: exit code " + ExitCodes.Describe(code) + "\n");
            sb.Append("no crash file in this run (work\\*_crash.txt): the process ended before its own handler could write one (a fast-fail, heap " +
                      "corruption, a stack overflow, abort(), or another program or a driver ended it)\n");
            sb.Append("the game ran " + Math.Max(0, (int)(DateTime.UtcNow - started).TotalSeconds) + " s; launcher " + Updater.Current.ToString(3) + "\n");
            sb.Append("last lines of game.log (its whole end is in this report's log):\n");
            foreach (var l in tail ?? new string[0]) sb.Append("  " + l + "\n");
            return sb.ToString();
        }

        /// <summary>what a report says besides its files: the entry's first line, the guest call stack, the GPU from game.log</summary>
        static void Fields(string entry, string logText, out string first, out string stack, out string gpu)
        {
            first = entry.Split('\n')[0].Trim();
            var st = Regex.Match(entry, @"guest call stack[^\n]*\n((?:\s+f_[0-9a-f]+[^\n]*\n)+)");
            var g = logText == null ? null : Regex.Match(logText, @"nvn_vk: using device \d+: ([^(\r\n]+)");
            stack = st.Success ? st.Groups[1].Value : null;
            gpu = g != null && g.Success ? g.Groups[1].Value.Trim() : null;
        }

        /// <summary>(os-protocol-v2) --play: SSBU Arena has no session there (the player signed in to OpenSmash Ultimate), so a crash is
        /// not sent from here: its report is prepared as Upload would send it (the same entry, caps and cleaning) in
        /// build\crash_reports\&lt;stamp&gt;-crash.txt and -game.log, and OpenSmash uploads it with its own session (bucket "crashes",
        /// crash_report_add, as SSBU Arena's launcher does). Returns the crash_report line's fields, or null when the game did not crash
        /// (no crash file of this run, and no abnormal exit code). Crash reports off: only that it crashed, no files. test: the newest
        /// crash file whatever its time (SSBU_ARENA_CRASH_TEST=1). The 10 newest reports are kept.</summary>
        public static Dictionary<string, object> Export(DateTime started, int? exitCode, bool test)
        {
            string file = NewCrashFile(test ? DateTime.MinValue : started);
            string kind = file != null ? "crash" : ExitCodes.ShouldReport(exitCode, false, ExitReportOn) ? "exit" : null;
            if (kind == null) return null;
            if (!Core.CrashReports)
            {
                Updater.Log("crash report (OpenSmash): the game " + (kind == "crash" ? "crashed" : "ended abnormally") + "; crash reports are off in the settings");
                return new Dictionary<string, object> { { "kind", kind }, { "send", false }, { "why", "crash_reports off" } };
            }
            string entry;
            if (kind == "crash")
            {
                string all = Tail(file, MaxCrash);
                int i = all.LastIndexOf("=== ", StringComparison.Ordinal);
                entry = Clean(i >= 0 ? all.Substring(i) : all);
            }
            else entry = Clean(ExitEntry(started, exitCode.Value, Core.LogTail(40)));
            string log = Path.Combine(Core.Build, "game.log");
            string logText = File.Exists(log) ? Clean(Tail(log, MaxLog)) : null;
            Fields(entry, logText, out string first, out string stack, out string gpu);
            string dir = Path.Combine(Core.Build, "crash_reports");
            Directory.CreateDirectory(dir);
            string stamp = DateTime.UtcNow.ToString("yyyyMMdd-HHmmss", System.Globalization.CultureInfo.InvariantCulture);
            string crashPath = Path.Combine(dir, stamp + "-crash.txt"), logPath = logText == null ? null : Path.Combine(dir, stamp + "-game.log");
            File.WriteAllText(crashPath, entry, new UTF8Encoding(false));
            if (logPath != null) File.WriteAllText(logPath, logText, new UTF8Encoding(false));
            try
            {
                foreach (var old in new DirectoryInfo(dir).GetFiles("*-crash.txt").OrderByDescending(f => f.Name).Skip(10))
                {
                    try { old.Delete(); } catch { }
                    try { File.Delete(Path.Combine(dir, old.Name.Replace("-crash.txt", "-game.log"))); } catch { }
                }
            }
            catch { }
            Updater.Log("crash report (OpenSmash): prepared for OpenSmash's upload: " + first);
            return new Dictionary<string, object>
            {
                { "kind", kind }, { "send", true }, { "product", "arena" }, { "stamp", stamp },
                { "crash_file", crashPath }, { "log_file", logPath },
                { "exception", first }, { "stack", stack }, { "gpu", gpu },
                { "version", Updater.Current.ToString(3) }, { "commit", Updater.Installed ? Updater.InstalledCommit() : null },
                { "windows", Environment.OSVersion.Version.ToString() }, { "exit_code", exitCode.HasValue ? (object)exitCode.Value : null },
            };
        }

        /// <summary>a crash entry and the end of game.log to the server (the bucket "crashes", crash_report_add: kind crash), with the
        /// caps and the cleaning of every crash report. Any failure stays in launcher_update.log only.</summary>
        static bool Upload(string entry)
        {
            try
            {
                string log = Path.Combine(Core.Build, "game.log");
                string logText = File.Exists(log) ? Clean(Tail(log, MaxLog)) : null;

                Fields(entry, logText, out string first, out string stackText, out string gpuText);
                string stamp = DateTime.UtcNow.ToString("yyyyMMdd-HHmmss", System.Globalization.CultureInfo.InvariantCulture);
                string folder = "r/" + Account.Me.Id + "/" + stamp;
                string crashPath = folder + "-crash.txt", logPath = logText == null ? null : folder + "-game.log";
                if (Environment.GetEnvironmentVariable("SSBU_ARENA_CRASH_TEST") == "1") { File.WriteAllText(Path.Combine(Core.Build, "crash_test_entry.txt"), entry); if (logText != null) File.WriteAllText(Path.Combine(Core.Build, "crash_test_log.txt"), logText); }
                Put(crashPath, entry);
                if (logPath != null) Put(logPath, logText);
                var args = new Dictionary<string, object>
                {
                    { "p_version", Updater.Current.ToString(3) }, { "p_commit", Updater.Installed ? Updater.InstalledCommit() : null },
                    { "p_exception", first }, { "p_stack", stackText },
                    { "p_gpu", gpuText }, { "p_windows", Environment.OSVersion.Version.ToString() },
                    { "p_log_path", logPath }, { "p_crash_path", crashPath },
                };
                Account.Rest("POST", "/rest/v1/rpc/crash_report_add", new JavaScriptSerializer().Serialize(args));
                Updater.Log("crash report sent: " + first);
                return true;
            }
            catch (Exception ex) { Updater.Log("crash report not sent: " + ex.Message); return false; }
        }
    }
}
