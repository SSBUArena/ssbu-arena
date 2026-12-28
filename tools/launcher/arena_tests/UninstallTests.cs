// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/uninstall-0281) --uninstall's plan (UninstallPlan.cs) on made-up folders in the temporary folder, --play's code after a
// relink, --page's busy rule (OsRules). Nothing is removed here: the plan only lists.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;

namespace Arena.Tests
{
    static partial class Program
    {
        static string Sha256Of(string text)
        {
            using (var h = SHA256.Create()) return string.Concat(h.ComputeHash(Encoding.UTF8.GetBytes(text)).Select(x => x.ToString("x2")));
        }

        /// <summary>a made-up install: sources listed in build\update_manifest.json (SHA-256 of their text), build\, deps\, the exe</summary>
        static string MadeUpInstall(string root, bool manifest = true)
        {
            var src = new Dictionary<string, string>
            {
                ["scripts/setup.py"] = "# setup\n", ["scripts/install.py"] = "# install\n", ["runtime/main.c"] = "int main;\n", ["README.md"] = "# SSBU Arena\n",
                ["Install SSBU.bat"] = "@echo off\n", ["tools/lifter/lift.py"] = "# lift\n", ["media/logo.svg"] = "<svg/>\n",
            };
            foreach (var kv in src) { string f = Path.Combine(root, kv.Key.Replace('/', '\\')); Directory.CreateDirectory(Path.GetDirectoryName(f)); File.WriteAllText(f, kv.Value); }
            Directory.CreateDirectory(Path.Combine(root, @"build\work"));
            File.WriteAllText(Path.Combine(root, @"build\state.json"), "{}");
            Directory.CreateDirectory(Path.Combine(root, @"deps\python"));
            File.WriteAllText(Path.Combine(root, @"deps\python\python.exe"), "x");
            File.WriteAllText(Path.Combine(root, "SSBU-Arena.exe"), "exe");
            File.WriteAllText(Path.Combine(root, "SSBU-Arena.exe.old"), "old exe");
            File.WriteAllText(Path.Combine(root, "runtime\\sdklift_gen.c"), "// generated\n");      // generated (.gitignore), not in the manifest
            Directory.CreateDirectory(Path.Combine(root, @"scripts\__pycache__"));
            File.WriteAllText(Path.Combine(root, @"scripts\__pycache__\install.cpython-312.pyc"), "pyc");
            if (manifest)
                File.WriteAllText(Path.Combine(root, @"build\update_manifest.json"), new JavaScriptSerializer().Serialize(new Dictionary<string, object>
                { ["commit"] = "0123456789abcdef", ["files"] = src.ToDictionary(kv => kv.Key, kv => (object)Sha256Of(kv.Value)) }));
            return Path.Combine(root, "SSBU-Arena.exe");
        }

        static void UninstallTests()
        {
            // --play after a relink (review 0.2.81 point 2) and --page's busy (point 3)
            Check(OsRules.PlayRelinkCode(false, "damaged ...", true) == OsCode.OpenSmashDataDamaged, "uninst81: --play relink damaged -> 15");
            Check(OsRules.PlayRelinkCode(false, "no OpenSmash found", false) == OsCode.SharedData, "uninst81: --play relink failed, not damaged -> 55");
            Check(OsRules.PlayRelinkCode(true, null, false) == OsCode.Ok, "uninst81: --play relinked -> ok");
            Check(OsRules.PlayRelinkCode(true, "still changed", false) == OsCode.SharedData, "uninst81: --play relinked but a problem left -> 55");
            Check(OsProtocol.Error2(OsCode.OpenSmashDataDamaged, "x")["action"] as string == "opensmash_files", "uninst81: 15 -> action opensmash_files");
            Check(OsRules.PageBusy(true, false, false, false) == null, "uninst81: --page opens when nothing else is open");
            Check(OsRules.PageBusy(false, false, false, false)?.Contains("page of SSBU Arena's window") == true, "uninst81: --page with another page open: busy");
            Check(OsRules.PageBusy(true, false, true, true)?.Contains("setup is running") == true, "uninst81: --page during a setup / --action: busy (setup)");
            Check(OsRules.PageBusy(true, true, false, true)?.Contains("being played") == true, "uninst81: --page during --play: busy (play)");
            Check(OsRules.PageBusy(true, false, false, true)?.Contains("launcher is open") == true, "uninst81: --page with the launcher open: busy (launcher)");

            string t = Path.Combine(Tmp, "uninst");
            // (a) a folder of its own: dedicated, everything but the exe whole
            string a = Path.Combine(t, "SSBU Arena");
            string exeA = MadeUpInstall(a);
            var p = UninstallPlan.ForRoot(a, exeA, false);
            var topA = Directory.EnumerateFileSystemEntries(a).Where(e => e != exeA).OrderBy(e => e, StringComparer.OrdinalIgnoreCase).ToList();
            Check(!p.Shared && p.NotArena.Count == 0 && p.Files.Count == 0 && p.Whole.SequenceEqual(topA), "uninst81: a dedicated install folder: all of it, whole (the exe after)");
            p = UninstallPlan.ForRoot(a, exeA, true);
            Check(p.Shared && p.NotArena.Count == 0 && !p.Whole.Contains(Path.Combine(a, "scripts")) && p.Files.Contains(Path.Combine(a, @"scripts\setup.py")),
                  "uninst81: the same folder as one of the user's own folders: shared (kept itself), the sources one by one");

            // (b) right in a "Downloads" with the player's files: only SSBU Arena's
            string b = Path.Combine(t, "Downloads");
            string exeB = MadeUpInstall(b);
            File.WriteAllText(Path.Combine(b, "holiday.jpg"), "photo");
            File.WriteAllText(Path.Combine(b, "config"), "a file named config");          // (0.2.77's crash: a file "config" in Downloads)
            Directory.CreateDirectory(Path.Combine(b, "Other Game"));
            File.WriteAllText(Path.Combine(b, @"Other Game\game.exe"), "game");
            File.WriteAllText(Path.Combine(b, @"tools\my_tool.exe"), "the player's own tool");    // in a folder that has SSBU Arena's name
            File.WriteAllText(Path.Combine(b, @"README.md.bak"), "x");
            File.WriteAllText(Path.Combine(b, "README.md"), "the player's README, not SSBU Arena's\n");   // same name, other content
            p = UninstallPlan.ForRoot(b, exeB, false);
            var na = new HashSet<string>(p.NotArena, StringComparer.OrdinalIgnoreCase);
            Check(p.Shared, "uninst81: a folder with other files: shared");
            Check(na.SetEquals(new[] { "holiday.jpg", "config", "Other Game", @"tools\my_tool.exe", "README.md.bak", "README.md" }.Select(x => Path.Combine(b, x))),
                  "uninst81: shared: the player's files (and a file with SSBU Arena's name but other content) not SSBU Arena's: " + string.Join(" | ", p.NotArena));
            Check(p.Whole.SequenceEqual(new[] { "build", "deps", @"scripts\__pycache__", "SSBU-Arena.exe.old" }.Select(x => Path.Combine(b, x)), StringComparer.OrdinalIgnoreCase),
                  "uninst81: shared: build, deps, __pycache__ and the old exe whole: " + string.Join(" | ", p.Whole));
            Check(p.Files.Contains(Path.Combine(b, @"scripts\install.py")) && p.Files.Contains(Path.Combine(b, @"runtime\sdklift_gen.c")) && p.Files.Contains(Path.Combine(b, "Install SSBU.bat"))
                  && !p.Files.Contains(exeB), "uninst81: shared: the sources with the manifest's SHA-256 and the generated files one by one, not the exe");
            Check(p.Folders.Contains(Path.Combine(b, "scripts")) && p.Folders.Contains(Path.Combine(b, "runtime")) && p.Folders.Contains(Path.Combine(b, @"tools\lifter"))
                  && !p.Folders.Contains(Path.Combine(b, "tools")), "uninst81: shared: the sources' folders removed only when nothing else is in them");
            Check(p.Entries().Contains(Path.Combine(b, "tools")) && !p.Entries().Contains(Path.Combine(b, "Other Game")), "uninst81: shared: the entries said");
            // no manifest: the sources cannot be told apart in a shared folder
            string c = Path.Combine(t, "NoManifest");
            string exeC = MadeUpInstall(c, false);
            File.WriteAllText(Path.Combine(c, "mine.txt"), "x");
            p = UninstallPlan.ForRoot(c, exeC, false);
            Check(p.Shared && p.Files.Count == 0 && p.NotArena.Contains(Path.Combine(c, "scripts")) && p.Whole.Contains(Path.Combine(c, "build")),
                  "uninst81: shared without the manifest: the sources left, build removed");

            // (c) a build folder elsewhere
            string d = Path.Combine(t, "D_Games");
            Directory.CreateDirectory(Path.Combine(d, @"work\x"));
            Directory.CreateDirectory(Path.Combine(d, @"saves\save_0000"));
            Directory.CreateDirectory(Path.Combine(d, "userdata_0"));
            File.WriteAllText(Path.Combine(d, "state.json"), "{}");
            File.WriteAllText(Path.Combine(d, "game.log"), "log");
            p = UninstallPlan.ForBuild(d, null, false);
            Check(!p.Shared && p.NotArena.Count == 0 && p.Whole.Count == 5, "uninst81: a build folder of its own: all of it");
            Directory.CreateDirectory(Path.Combine(d, "Celeste"));
            File.WriteAllText(Path.Combine(d, "notes.txt"), "x");
            p = UninstallPlan.ForBuild(d, null, false);
            Check(p.Shared && p.NotArena.Count == 2 && p.Whole.Count == 5 && !p.Whole.Contains(Path.Combine(d, "Celeste")), "uninst81: a build folder among other things: only SSBU Arena's");
            // (13.0.4 -> 13.0.5, scripts/game_move.py) a move that has not ended: its folders go too, others of the same name stay
            string m = Path.Combine(t, "M_Games");
            foreach (var x in new[] { @"next\work", @"old_game_2\work", @"dump.old_13.0.4\romfs", "dump.old_13.0.4_2", "saves", "work" }) Directory.CreateDirectory(Path.Combine(m, x));
            foreach (var x in new[] { @"next\ours.txt", @"old_game_2\ours.txt", "game_move.json", "state.json" }) File.WriteAllText(Path.Combine(m, x), "{}");
            p = UninstallPlan.ForBuild(m, null, false);
            Check(!p.Shared && p.NotArena.Count == 0 && p.Whole.Count == 8, "uninst: a move of the game that has not ended: all of it");
            string q = Path.Combine(t, "Q_Games");
            foreach (var x in new[] { @"next\pictures", @"old_game\work", "dump.old_mine", "dump.old_13.0.5", "work" }) Directory.CreateDirectory(Path.Combine(q, x));
            File.WriteAllText(Path.Combine(q, @"old_game\state.json"), "{}");      // (a game folder of the player's: no mark of the move in it)
            p = UninstallPlan.ForBuild(q, null, false);
            Check(p.Shared && p.NotArena.Count == 4 && p.Whole.Count == 1, "uninst: folders of the player with near names: kept");
            Check(UninstallPlan.ForBuild(Path.Combine(t, "SSBU Arena", "build"), null, true).Shared, "uninst81: a build folder that is one of the user's own folders: kept");
        }
    }
}
