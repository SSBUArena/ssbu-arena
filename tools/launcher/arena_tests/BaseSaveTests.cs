// SPDX-License-Identifier: GPL-3.0-or-later
// (make-save) tests of tools/launcher/arena/BaseSave.cs: the launcher ships no save any more (no base_save.zip, no embedded
// resource); it only changes known fields of a save the game made (Core.MakeSave). Made-up saves only: random bytes of the
// right size and header, the starters selectable, no game data.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using Arena;

namespace Arena.Tests
{
    static partial class Program
    {
        static byte[] MadeUpFresh(int seed)
        {
            var r = new Random(seed);
            var d = new byte[BaseSave.Size];
            r.NextBytes(d);
            BitConverter.GetBytes(BaseSave.Size).CopyTo(d, 0); BitConverter.GetBytes(BaseSave.Format).CopyTo(d, 4); BitConverter.GetBytes(0xD004).CopyTo(d, 8);
            for (int n = 0; n < 86; n++) for (int k = 0; k < 8; k++) d[BaseSave.Flags + 8 * n + k] = 0;      // a new save: nothing selectable ...
            foreach (int n in BaseSave.Starters) d[BaseSave.Flags + 8 * n] = 1;                               // ... but the eight starters
            for (int k = 0; k < 160; k++) for (int b = 0; b < 8; b++) d[BaseSave.Milestones + 8 * k + b] = 0;      // no milestone record ...
            for (int k = 0; k < 20; k++) d[BaseSave.MilestonesReached + k] = 0;                                    // ... none reached
            return d;
        }

        static string SaveDir(string name, byte[] d)
        {
            string saves = Path.Combine(Tmp, name);
            Directory.CreateDirectory(Path.Combine(saves, @"save\save_data"));
            if (d != null) File.WriteAllBytes(BaseSave.SaveFile(saves), d);
            return saves;
        }

        static void BaseSaveTests()
        {
            // the record format: the old base save's first record (runtime/nnfs.c SYSAVE_BASE_FIRST: 2026-10-29 09:47:55, how 4)
            Check(BaseSave.MilestoneRecord(new DateTime(2026, 10, 29, 9, 47, 55), 4) == 0x80040037BD3DA7EAUL, "make-save: milestone record = the game's format (nnfs.c SYSAVE_BASE_FIRST)");
            Check(BaseSave.MilestoneRecord(new DateTime(2026, 10, 29, 10, 7, 7), 4) == 0x800400071D5DA7EAUL, "make-save: milestone record of 10:07:07");

            // UnlockIn: the 66 base-game fighters not starters, flags [1..3] cleared, DLC (74..) untouched
            var d = MadeUpFresh(11);
            for (int n = 0; n < 74; n++) if (!BaseSave.Starters.Contains(n)) { d[BaseSave.Flags + 8 * n + 1] = 0; d[BaseSave.Flags + 8 * n + 2] = 0; }
            var before = (byte[])d.Clone();
            var got = BaseSave.UnlockIn(d);
            Check(got != null && got.Count == 66, "make-save: 66 fighters unlocked in a new save");
            Check(Enumerable.Range(0, 74).All(n => d[BaseSave.Flags + 8 * n] == 1), "make-save: every base-game fighter selectable");
            Check(Enumerable.Range(74, 12).All(n => d[BaseSave.Flags + 8 * n] == 0), "make-save: DLC fighters untouched");
            int changed = Enumerable.Range(0, d.Length).Count(i => d[i] != before[i]);
            Check(changed == 66 && Enumerable.Range(0, d.Length).Where(i => d[i] != before[i]).All(i => i >= BaseSave.Flags && i < BaseSave.Flags + 8 * 74 && (i - BaseSave.Flags) % 8 == 0),
                  "make-save: only the 66 selectable bytes change (" + changed + ")");
            Check(BaseSave.UnlockIn(d).Count == 0, "make-save: unlock twice = nothing");
            var bad = MadeUpFresh(12); bad[BaseSave.Flags + 8 * 2] = 0;
            Check(BaseSave.UnlockIn(bad) == null, "make-save: a starter locked = an unknown save, left alone");
            bad = MadeUpFresh(13); bad[BaseSave.Flags + 8 * 40] = 2;
            Check(BaseSave.UnlockIn(bad) == null, "make-save: an unknown fighter state = left alone");
            bad = MadeUpFresh(14); bad[4] = 0x1C;
            Check(BaseSave.UnlockIn(bad) == null, "make-save: another format = left alone");
            Check(BaseSave.UnlockIn(new byte[100]) == null, "make-save: another size = left alone");

            // FirstStartIn: records 0 and 2..65 dated now, how 4, their bits; 1 and 66.. untouched; twice = nothing; a record kept
            d = MadeUpFresh(15);
            var at = new DateTime(2026, 12, 11, 10, 0, 0);
            BitConverter.GetBytes(0x8002000000000000UL | 2025).CopyTo(d, BaseSave.Milestones + 8 * 5);      // one the game wrote already, not reached
            before = (byte[])d.Clone();
            int w = BaseSave.FirstStartIn(d, at);
            Check(w == 65, "make-save: 65 first-start milestones (" + w + ")");
            bool R(byte[] x, int m) => (x[BaseSave.MilestonesReached + m / 8] >> (m % 8) & 1) != 0;
            ulong Rec(byte[] x, int m) => BitConverter.ToUInt64(x, BaseSave.Milestones + 8 * m);
            Check(R(d, 0) && !R(d, 1) && Enumerable.Range(2, 64).All(m => R(d, m)) && !R(d, 66), "make-save: reached bits 0, 2..65 only");
            Check(Rec(d, 0) == BaseSave.MilestoneRecord(at, 4) && Rec(d, 65) == BaseSave.MilestoneRecord(at, 4) && Rec(d, 1) == 0 && Rec(d, 66) == 0, "make-save: records 0 and 2..65 dated now, how 4");
            Check(Rec(d, 5) == (0x8002000000000000UL | 2025), "make-save: a record already there is kept");
            Check(Enumerable.Range(0, d.Length).Where(i => d[i] != before[i]).All(i => (i >= BaseSave.Milestones && i < BaseSave.Milestones + 8 * 66) || (i >= BaseSave.MilestonesReached && i < BaseSave.MilestonesReached + 9)),
                  "make-save: nothing else changes");
            Check(BaseSave.FirstStartIn(d, at.AddDays(1)) == 0 && Rec(d, 0) == BaseSave.MilestoneRecord(at, 4), "make-save: twice = nothing");

            // Made: the game's committed save only
            string s0 = SaveDir("none", null);
            Check(!BaseSave.Exists(s0) && !BaseSave.Made(s0), "make-save: no save = not made");
            string s1 = SaveDir("fresh", MadeUpFresh(16));
            Check(BaseSave.Exists(s1) && BaseSave.Made(s1), "make-save: a committed save of the known layout = made");
            File.WriteAllText(Path.Combine(s1, "save.commit"), "x");
            Check(!BaseSave.Made(s1), "make-save: a commit in progress (save.commit) = not made yet");
            File.Delete(Path.Combine(s1, "save.commit"));
            string s2 = SaveDir("short", new byte[1000]);
            Check(BaseSave.Exists(s2) && !BaseSave.Made(s2), "make-save: a save of another layout exists but is not one the game made here");

            // Ensure: never makes or copies a save; an existing one only gets its fighters
            Check(BaseSave.Ensure(s0) == "" && !File.Exists(BaseSave.SaveFile(s0)) && Directory.GetFiles(s0, "*", SearchOption.AllDirectories).Length == 0, "make-save: Ensure without a save writes nothing (no base save)");
            string r1 = BaseSave.Ensure(s1);
            var d1 = File.ReadAllBytes(BaseSave.SaveFile(s1));
            Check(r1.StartsWith("66 ") && Enumerable.Range(0, 74).All(n => d1[BaseSave.Flags + 8 * n] == 1), "make-save: Ensure unlocks the made save: " + r1);
            Check(Directory.Exists(Path.Combine(s1, "save-backups")) && Directory.GetFiles(Path.Combine(s1, "save-backups")).Length == 1, "make-save: Ensure keeps a copy first");
            Check(BaseSave.Ensure(s1) == "", "make-save: Ensure twice = nothing");
            var other = MadeUpFresh(17); other[BaseSave.Flags] = 0;      // Mario locked: not a layout Ensure knows
            string s3 = SaveDir("other", other);
            Check(BaseSave.Ensure(s3) == "" && File.ReadAllBytes(BaseSave.SaveFile(s3)).SequenceEqual(other), "make-save: an unknown save is never changed");

            // (0.2.95) Options > Online answered once in a new save; a player's own choices never touched
            byte[] on = MadeUpFresh(19), was;
            foreach (int o in BaseSave.OnlineOptionsMarks) on[o] = 0;
            Array.Clear(on, BaseSave.OnlineOptions, 16); on[BaseSave.OnlineOptions + 10] = on[BaseSave.OnlineOptions + 11] = on[BaseSave.OnlineOptions + 14] = 1;
            was = (byte[])on.Clone();
            Check(BaseSave.OnlineOptionsIn(on) && on[BaseSave.OnlineOptions] == 9 && BaseSave.OnlineOptionsMarks.All(o => on[o] == 1), "online options: answered in a new save");
            Check(Enumerable.Range(0, on.Length).All(i => on[i] == was[i] || i >= BaseSave.OnlineOptions && i < BaseSave.OnlineOptions + 16 || BaseSave.OnlineOptionsMarks.Contains(i)), "online options: nothing else changes");
            Check(!BaseSave.OnlineOptionsIn(on), "online options: twice = nothing");
            foreach (int o in new[] { BaseSave.OnlineOptions, BaseSave.OnlineOptions + 5, BaseSave.OnlineOptionsMarks[0], BaseSave.OnlineOptionsMarks[1] })
            {
                var mine = (byte[])was.Clone(); mine[o] = 3; var keep = (byte[])mine.Clone();
                Check(!BaseSave.OnlineOptionsIn(mine) && mine.SequenceEqual(keep), "online options: a save with something there at 0x" + o.ToString("x") + " is not touched");
            }
            Environment.SetEnvironmentVariable("SSBU_ARENA_ONLINE_OPTIONS", "0");
            Check(!BaseSave.OnlineOptionsIn((byte[])was.Clone()), "online options: SSBU_ARENA_ONLINE_OPTIONS=0: not answered");
            Environment.SetEnvironmentVariable("SSBU_ARENA_ONLINE_OPTIONS", null);
            string so = SaveDir("online", was);
            string answered = BaseSave.Ensure(so);
            Check(answered.Contains("66 base-game fighters unlocked, the online options") && BaseSave.Ensure(so) == "", "online options: Ensure answers them with the fighters: " + answered);

            // FirstStart + Complete on the made save (file level)
            string fs = BaseSave.FirstStart(s1);
            d1 = File.ReadAllBytes(BaseSave.SaveFile(s1));
            Check(fs.Contains("65 first-start") && R(d1, 0) && R(d1, 65), "make-save: FirstStart on the file: " + fs);
            Check(BaseSave.FirstStart(s1) == "", "make-save: FirstStart twice = nothing");
            string c = BaseSave.Complete(s1);
            d1 = File.ReadAllBytes(BaseSave.SaveFile(s1));
            bool Bit(int b) => (d1[BaseSave.Challenges + b / 8] >> (b % 8) & 1) != 0;
            Check(c.StartsWith("complete save:") && Enumerable.Range(0, BaseSave.ChallengeCount).All(k => Bit(3 * k) && Bit(3 * k + 1)) && R(d1, 133) && R(d1, 134), "make-save: Complete on the made save: " + c);
            Check(d1.Length == BaseSave.Size && BitConverter.ToInt32(d1, 0) == BaseSave.Size && BitConverter.ToInt32(d1, 4) == BaseSave.Format, "make-save: size and header kept");

            // no save shipped: neither the file nor the embedded resource
            string arena = FindArenaDir();
            Check(arena != null, "make-save: tools/launcher/arena found");
            if (arena != null)
            {
                Check(!File.Exists(Path.Combine(arena, @"Assets\base_save.zip")), "make-save: no Assets\\base_save.zip");
                Check(!File.ReadAllText(Path.Combine(arena, "ArenaLauncher.csproj")).Contains("base_save"), "make-save: no base_save resource in ArenaLauncher.csproj");
                var zips = Directory.GetFiles(arena, "*.zip", SearchOption.AllDirectories).Where(f => !f.Contains(@"\bin\") && !f.Contains(@"\obj\")).ToList();
                Check(zips.Count == 0, "make-save: no zip in the launcher's sources (" + string.Join(", ", zips) + ")");
            }
            Check(typeof(BaseSave).Assembly.GetManifestResourceNames().All(n => !n.Contains("base_save")), "make-save: no base_save resource");

            // Writable: a folder that can be written; one under a file cannot (the player is told, nothing is left behind)
            string wr = Path.Combine(Tmp, "writable");
            Check(BaseSave.Writable(wr) == null && Directory.Exists(wr) && Directory.GetFileSystemEntries(wr).Length == 0, "make-save: Writable = made, nothing left in it");
            string blocker = Path.Combine(Tmp, "a_file"); File.WriteAllText(blocker, "x");
            string nw = BaseSave.Writable(Path.Combine(blocker, "saves"));
            Check(nw != null && nw.Contains("cannot be written") && nw.Contains("PLAY again"), "make-save: Writable of an impossible folder = a message for the player");
            string ro = Path.Combine(Tmp, "readonly_saves"); Directory.CreateDirectory(ro);
            var acl = Directory.GetAccessControl(ro);
            var deny = new System.Security.AccessControl.FileSystemAccessRule(System.Security.Principal.WindowsIdentity.GetCurrent().User,
                System.Security.AccessControl.FileSystemRights.WriteData | System.Security.AccessControl.FileSystemRights.CreateFiles, System.Security.AccessControl.AccessControlType.Deny);
            acl.AddAccessRule(deny); Directory.SetAccessControl(ro, acl);
            string nro = BaseSave.Writable(ro);
            acl.RemoveAccessRule(deny); Directory.SetAccessControl(ro, acl);
            Check(nro != null && nro.Contains("cannot be written") && Directory.GetFileSystemEntries(ro).Length == 0, "make-save: Writable of a folder without the right to write = a message, nothing written");

            // MakeLimit: 4 minutes, or SSBU_ARENA_MAKESAVE_S seconds
            Check(BaseSave.MakeLimit(null) == TimeSpan.FromMinutes(4) && BaseSave.MakeLimit("") == TimeSpan.FromMinutes(4) && BaseSave.MakeLimit("x") == TimeSpan.FromMinutes(4) && BaseSave.MakeLimit("-3") == TimeSpan.FromMinutes(4), "make-save: limit 4 min by default");
            Check(BaseSave.MakeLimit(" 20 ") == TimeSpan.FromSeconds(20), "make-save: SSBU_ARENA_MAKESAVE_S");

            // KillOnExit: a hidden child ends when the launcher's job closes (as when the launcher's process ends, killed or crashed)
            var child = Process.Start(new ProcessStartInfo(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "ping.exe"), "-n 60 127.0.0.1") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true });
            bool tied = KillOnExit.Add(child);
            Check(tied && !child.WaitForExit(500), "make-save: the hidden child is tied to the launcher and runs");
            KillOnExit.CloseForTest();
            Check(child.WaitForExit(5000), "make-save: the hidden child ends with the launcher (job closed)");
            try { if (!child.HasExited) child.Kill(); } catch { }
        }

        static string FindArenaDir()
        {
            for (var dir = new DirectoryInfo(AppDomain.CurrentDomain.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string a = Path.Combine(dir.FullName, @"tools\launcher\arena");
                if (File.Exists(Path.Combine(a, "ArenaLauncher.csproj"))) return a;
                if (dir.Name == "launcher" && File.Exists(Path.Combine(dir.FullName, @"arena\ArenaLauncher.csproj"))) return Path.Combine(dir.FullName, "arena");
            }
            return null;
        }
    }
}
