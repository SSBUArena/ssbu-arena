// (29/12) RunLogs.cs: the logs of the starts before, and which entries of a report file are this run's
using System;
using System.IO;

namespace Arena.Tests
{
    static partial class Program
    {
        static void RunLogTests()
        {
            string d = Path.Combine(Path.GetTempPath(), "arena_runlogs_" + Guid.NewGuid().ToString("N")), logs = Path.Combine(d, "logs"), g = Path.Combine(d, "game.log");
            Directory.CreateDirectory(d);
            RunLogs.Keep(g, logs, null); Check(!Directory.Exists(logs), "no log yet: nothing is made");
            for (int k = 1; k <= 5; k++) { File.WriteAllText(g, "start " + k); RunLogs.Keep(g, logs, null); Check(!File.Exists(g), "start " + k + ": the log is put aside"); }
            string R(int k) => File.ReadAllText(Path.Combine(logs, "game." + k + ".log"));
            Check(R(1) == "start 5" && R(2) == "start 4" && R(3) == "start 3" && Directory.GetFiles(logs).Length == 3, "the last three stay, the newest is 1");
            File.WriteAllText(g, "held"); string said = null;
            using (new FileStream(g, FileMode.Open, FileAccess.Read, FileShare.Read)) RunLogs.Keep(g, logs, x => said = x);
            Check(said != null && File.ReadAllText(g) == "held", "a log somebody holds: said, never an exception");
            File.Delete(g); foreach (var f in Directory.GetFiles(logs)) File.Delete(f); Directory.Delete(logs); Directory.Delete(d);
            string all = "=== 2026-12-29 22:00:00  DESYNC: a\nx\n=== 2026-12-29 22:58:51  DESYNC: b\ny\n=== 2026-12-29 23:10:00  DESYNC: c\n";
            var at = new DateTime(2026, 12, 29, 22, 30, 0);
            string e = RunLogs.Entries(all, at);
            Check(e != null && e.StartsWith("=== 2026-12-29 22:58:51  DESYNC: b\ny\n") && e.EndsWith("DESYNC: c\n") && !e.Contains(": a"), "only this run's entries, whole");
            Check(RunLogs.Entries(all, at.AddHours(1)) == null && RunLogs.Entries("", at) == null && RunLogs.Entries(null, at) == null, "none of this run: null");
        }
    }
}
