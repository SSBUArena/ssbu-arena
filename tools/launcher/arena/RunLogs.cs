// (29/12) the logs of the runs before, and the entries a run wrote in a report file. By itself, so arena_tests can try it.
using System;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;

namespace Arena
{
    public static class RunLogs
    {
        /// <summary>the log of the start before is kept: dir\game.1.log is the newest, up to game.3.log. A start wrote over the only log of
        /// a match gone wrong a minute before. Never stops a start.</summary>
        public static void Keep(string log, string dir, Action<string> say)
        {
            try
            {
                var f = new FileInfo(log); if (!f.Exists || f.Length == 0) return;
                string Old(int k) => Path.Combine(dir, "game." + k + ".log");
                Directory.CreateDirectory(dir);
                if (File.Exists(Old(3))) File.Delete(Old(3));
                for (int k = 2; k > 0; k--) if (File.Exists(Old(k))) File.Move(Old(k), Old(k + 1));
                File.Move(log, Old(1));
            }
            catch (Exception ex) { say?.Invoke("PLAY: the log of the last start was not kept: " + ex.Message); }
        }

        /// <summary>of a file's "=== yyyy-MM-dd HH:mm:ss ..." entries, those from that moment on (local time); null = none</summary>
        public static string Entries(string all, DateTime from)
        {
            var sb = new StringBuilder();
            foreach (Match m in Regex.Matches(all ?? "", @"(?ms)^=== (\d{4}-\d\d-\d\d \d\d:\d\d:\d\d).*?(?=^=== |\z)"))
                if (DateTime.TryParseExact(m.Groups[1].Value, "yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture, DateTimeStyles.None, out var t) && t >= from.AddSeconds(-1)) sb.Append(m.Value);
            return sb.Length > 0 ? sb.ToString() : null;
        }
    }
}
