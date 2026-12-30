// SPDX-License-Identifier: GPL-3.0-or-later
// Shared game data: a player who also has OpenSmash Ultimate keeps the game's data once. The install reads OpenSmash's files in
// place through <build>\dump_shared\romfs\data.arcl, a map that scripts/shared_gamedata.py makes (runtime/arclink.c reads it;
// tools/nro/arc_file.py says the format). Nothing is written in OpenSmash's folder.
//   - Problem(): the cheap check before every start (sizes and dates of the files the map reads, and of OpenSmash's game data
//     cfg and layer map): a fraction of a second, no file is read through
//   - Relink(): the map made again (shared_gamedata.py relink, about 2 s, no compile) when OpenSmash rewrote, re-extracted or
//     moved its files; it refuses a modded map, another game update, incomplete data (the reason comes back)
//   - DeleteOwnDump(): Arena's old copy (build\dump), only when the link is in use and checked, only after the player's
//     confirmation (MainWindow.Shared.cs), never anything else
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;

namespace Arena
{
    static class SharedData
    {
        public static string LinkedDump => Path.Combine(Core.Build, "dump_shared");
        public static string OwnDump => Path.Combine(Core.Build, "dump");
        static readonly Dictionary<uint, string> Builds = new Dictionary<uint, string> { { 0x39c7a90, "13.0.2" }, { 0x39c7e90, "13.0.4" }, { 0x39c8440, "13.0.5" } };   // scripts/setup.py GAME_BUILDS

        static bool Same(string a, string b)
        {
            try { return string.Equals(Path.GetFullPath(a).TrimEnd('\\'), Path.GetFullPath(b).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase); }
            catch { return false; }
        }

        /// <summary>this install reads its game data through the link (state.json's romfs is dump_shared\romfs)</summary>
        public static bool InUse => Core.RomFS != null && Same(Core.RomFS, Path.Combine(LinkedDump, "romfs"));

        /// <summary>(fix/0281) InUse also before Core.Load (the update window runs install.py before the launcher read state.json)</summary>
        public static bool InUseNow()
        {
            if (Core.RomFS != null) return InUse;
            try
            {
                var m = System.Text.RegularExpressions.Regex.Match(File.ReadAllText(Path.Combine(Core.Build, "state.json")), "\"romfs\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"");
                return m.Success && Same(System.Text.RegularExpressions.Regex.Unescape(m.Groups[1].Value), Path.Combine(LinkedDump, "romfs"));
            }
            catch { return false; }
        }

        /// <summary>(fix/0281) an install that OpenSmash Ultimate's launcher set up or updated (--setup-from-opensmash writes this log)</summary>
        public static bool MadeByOpenSmash(string build) => !string.IsNullOrEmpty(build) && File.Exists(Path.Combine(build, @"logs\os_setup.log"));

        /// <summary>(fix/0281) the same folder (full paths, case and the last '\' ignored)</summary>
        public static bool SameDir(string a, string b) => Same(a, b);

        static long FileTime(FileInfo f) => f.LastWriteTimeUtc.ToFileTimeUtc();

        /// <summary>null when the link can be used as it is; else what changed. Reads only data.arcl's header, shared_from.json
        /// and the sizes and dates of the files they name.</summary>
        public static string Problem()
        {
            string arcl = Path.Combine(LinkedDump, @"romfs\data.arcl");
            try
            {
                if (!File.Exists(arcl)) return arcl + " is not there";
                byte[] d = File.ReadAllBytes(arcl);
                if (d.Length < 24 || !(Encoding.ASCII.GetString(d, 0, 8) is "SSBUARCL" or "SSBUARCK")) return arcl + " is not a linked archive";
                uint ns = BitConverter.ToUInt32(d, 16);
                int pos = 24;
                for (uint i = 0; i < ns; i++)
                {
                    long size = BitConverter.ToInt64(d, pos), mt = BitConverter.ToInt64(d, pos + 8);
                    int n = BitConverter.ToInt32(d, pos + 16);
                    string p = Encoding.UTF8.GetString(d, pos + 20, n);
                    pos += 20 + n;
                    var fi = new FileInfo(p);
                    if (!fi.Exists) return p + " is not there any more";
                    if (fi.Length != size || FileTime(fi) != mt) return p + " changed since the link was made";
                }
                foreach (var kv in Stamps())
                {
                    var fi = new FileInfo(kv.Key);
                    if (!fi.Exists) return kv.Key + " is not there any more";
                    if (fi.Length != kv.Value.Item1 || FileTime(fi) != kv.Value.Item2) return kv.Key + " changed since the link was made";
                }
                if (Strict && ChecksOf() < ChecksVersion) return "the link was made without the content check of this SSBU Arena";      // (0.2.64's links: checked and made again)
                return null;
            }
            catch (Exception e) { return arcl + ": " + e.Message; }
        }

        static Dictionary<string, object> FromJson()
        {
            try { return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(LinkedDump, "shared_from.json"))); }
            catch { return null; }
        }

        static IEnumerable<KeyValuePair<string, Tuple<long, long>>> Stamps()
        {
            var j = FromJson();
            if (j == null || !j.TryGetValue("stamps", out var st) || !(st is Dictionary<string, object> m)) yield break;
            foreach (var kv in m)
                if (kv.Value is ArrayList a && a.Count == 2)
                    yield return new KeyValuePair<string, Tuple<long, long>>(kv.Key, Tuple.Create(Convert.ToInt64(a[0]), Convert.ToInt64(a[1])));
        }

        /// <summary>shared_from.json's "checks": 2 = made with the content check (fix/shared-install), 1 = without (0.2.64)</summary>
        static int ChecksOf()
        {
            var j = FromJson();
            try { return j != null && j.TryGetValue("checks", out var c) ? Convert.ToInt32(c) : 1; } catch { return 1; }
        }

        /// <summary>the OpenSmash folder the link was made from (shared_from.json), or null</summary>
        public static string LinkedFrom() { var j = FromJson(); return j != null && j.TryGetValue("root", out var r) ? r as string : null; }

        /// <summary>an OpenSmash Ultimate install folder: its setup script and its game data folder</summary>
        public static bool IsOpenSmash(string dir) =>
            !string.IsNullOrEmpty(dir) && File.Exists(Path.Combine(dir, @"tools\install_windowsmash.ps1")) && Directory.Exists(Path.Combine(dir, @"dump\modules"));

        /// <summary>the game update of an OpenSmash install (its exefs main), or null when Arena does not handle it</summary>
        public static string Version(string dir)
        {
            try { return DumpVersion(Path.Combine(dir, "dump")); } catch { return null; }
        }

        /// <summary>the game build of a dump folder (exefs\main's code size), null when unknown</summary>
        public static string DumpVersion(string dump)
        {
            try
            {
                using (var f = File.OpenRead(Path.Combine(dump, @"exefs\main")))
                {
                    var h = new byte[0x20];
                    if (f.Read(h, 0, 0x20) != 0x20 || Encoding.ASCII.GetString(h, 0, 4) != "NSO0") return null;
                    return Builds.TryGetValue(BitConverter.ToUInt32(h, 0x18), out var v) ? v : null;
                }
            }
            catch { return null; }
        }

        /// <summary>the OpenSmash Ultimate install on this PC whose game data can be shared (launcher.ini opensmash_path, the folder
        /// OpenSmash remembers, its shortcuts: OpenSmash.Find), or null. Only names and an 32-byte header are read.</summary>
        public static string FindOpenSmash()
        {
            try
            {
                string set = (Core.OpenSmashPath ?? "").Trim().Trim('"');
                if (IsOpenSmash(set)) return Path.GetFullPath(set).TrimEnd('\\');
                string exe = OpenSmash.Find(out _);
                string dir = exe == null ? null : Path.GetDirectoryName(exe);
                if (IsOpenSmash(dir)) return Path.GetFullPath(dir).TrimEnd('\\');
                string from = LinkedFrom();
                if (IsOpenSmash(from)) return from;
            }
            catch { }
            return null;
        }

        /// <summary>(fix/shared-install) SSBU_SHARED_STRICT=0: as 0.2.64 (the quick look below only, and links made by 0.2.64 kept
        /// as they are). Otherwise the question is asked only for an OpenSmash install whose game data shared_gamedata.py check
        /// accepts (its layout one Arena knows, data.arc read through it the game build's own: header, file table and samples),
        /// and a link made without that check is checked and made again before the next start.</summary>
        public static bool Strict => Environment.GetEnvironmentVariable("SSBU_SHARED_STRICT") != "0";
        public const int ChecksVersion = 2;         // scripts/shared_gamedata.py CHECKS_VERSION
        /// <summary>why the OpenSmash install found was not offered (Candidate), or null</summary>
        public static string WhyNot;
        static string checkedKey, checkedWhy;       // the last check: its folder and the dates of its game data files; its answer

        /// <summary>a usable OpenSmash install with a game update Arena handles: (folder, update), or null (WhyNot says why when an
        /// install was found)</summary>
        public static Tuple<string, string> Candidate()
        {
            WhyNot = null;
            string dir = FindOpenSmash();
            if (dir == null) return null;
            string v = Version(dir);
            if (v == null) { WhyNot = "its game update is not one SSBU Arena handles"; return null; }
            string mod = Path.Combine(dir, @"dump\modules");
            if (!File.Exists(Path.Combine(mod, "romfs_vanilla.cfg")) && !File.Exists(Path.Combine(mod, "romfs.cfg"))) { WhyNot = "its game data is not set up"; return null; }
            // (fix/install-launcher-errors) blocks OpenSmash's installer could not confirm: install.py refuses that game data
            // (shared_gamedata.py), so it is not offered either (0.2.74 asked, then the install stopped: 4 reports). Read here, without Python.
            // (fix/launcher-0277) only with SSBU_SHARED_UNVERIFIED=refuse (0.2.76) or SSBU_SHARED_STRICT=0: OpenSmash itself goes on
            // with such data (a warning), and shared_gamedata.py's data.arc checks decide instead (Check below; every byte before the link)
            bool unverified = Unverified(dir);
            if (unverified && UnverifiedRefused)
            {
                WhyNot = @"OpenSmash could not confirm some blocks of its game data (dump\modules\romfs.unverified.txt)";
                Updater.Log("shared data: OpenSmash Ultimate in " + dir + " not offered: " + WhyNot);
                return null;
            }
            if (unverified) Updater.Log("shared data: OpenSmash Ultimate in " + dir + @" lists blocks its installer could not confirm (dump\modules\romfs.unverified.txt): not refused for that, its data.arc is checked");
            if (Strict)
            {
                string why = Check(dir);
                if (why != null) { WhyNot = why; Updater.Log("shared data: OpenSmash Ultimate in " + dir + " not offered: " + why); return null; }
            }
            return Tuple.Create(dir, v);
        }

        /// <summary>shared_gamedata.py check (about a second the first time; the answer kept while OpenSmash's game data files keep
        /// their dates): null when its game data can be shared, else why not. No Python yet (a first install): null, the installer
        /// makes the same check before it links anything.</summary>
        /// <summary>(fix/launcher-0277) scripts/shared_gamedata.py unverified_refused: SSBU_SHARED_UNVERIFIED=refuse, or not strict</summary>
        public static bool UnverifiedRefused =>
            !Strict || string.Equals((Environment.GetEnvironmentVariable("SSBU_SHARED_UNVERIFIED") ?? "").Trim(), "refuse", StringComparison.OrdinalIgnoreCase);

        /// <summary>dump\modules\romfs.unverified.txt lists blocks (a line that starts with a digit: shared_gamedata.py _check)</summary>
        public static bool Unverified(string dir)
        {
            try
            {
                string f = Path.Combine(dir, @"dump\modules\romfs.unverified.txt");
                return File.Exists(f) && File.ReadLines(f).Any(l => l.Length > 0 && char.IsDigit(l[0]));
            }
            catch { return false; }
        }

        /// <summary>the scripts of this install were just replaced: the answer of the older ones is asked again</summary>
        public static void AskAgain() { lock (typeof(SharedData)) { checkedKey = null; checkedWhy = null; } }

        /// <summary>an install about to get this release's scripts: is there an OpenSmash with the game update the new game is made
        /// from? The older scripts' check does not count (0.2.92's refuses game data read in place from the encrypted file); the
        /// new ones check it before anything is linked.</summary>
        public static bool HasWanted()
        {
            try
            {
                string dir = FindOpenSmash();
                if (dir == null || Version(dir) != GameUpdate.Wanted) return false;
                string mod = Path.Combine(dir, @"dump\modules");
                return File.Exists(Path.Combine(mod, "romfs_vanilla.cfg")) || File.Exists(Path.Combine(mod, "romfs.cfg"));
            }
            catch { return false; }
        }

        static string Check(string dir)
        {
            string py = Installer.Python;
            // (fix/install-launcher-errors) Installer.Root: during the first install Core.Repo is still null (it is read at the start),
            // so the check never ran and every OpenSmash install was offered, also those install.py then refuses
            string repo = Installer.Root;
            if (py == null || repo == null || !File.Exists(Path.Combine(repo, @"scripts\shared_gamedata.py"))) return null;
            string key = dir;
            try
            {
                foreach (var n in new[] { "romfs.cfg", "romfs_vanilla.cfg", "romfs.layers", "romfs.unverified.txt", "romfs.crypt" })
                {
                    var fi = new FileInfo(Path.Combine(dir, @"dump\modules", n));
                    key += "|" + (fi.Exists ? fi.Length + ":" + fi.LastWriteTimeUtc.Ticks : "-");
                }
            }
            catch { }
            lock (typeof(SharedData)) if (key == checkedKey) return checkedWhy;
            string why = null;
            var psi = new ProcessStartInfo(py, "-u scripts\\shared_gamedata.py check " + Installer.Q(dir))
            { WorkingDirectory = repo, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8 };
            ProcessEnv.Set(psi, "PYTHONIOENCODING", "utf-8");
            try
            {
                using (var p = Process.Start(psi))
                {
                    var err = p.StandardError.ReadToEndAsync();
                    string o = p.StandardOutput.ReadToEnd();
                    if (!p.WaitForExit(120000)) { try { p.Kill(); } catch { } return "the check of its game data took too long"; }
                    if (p.ExitCode != 0)
                    {
                        string line = o.Split('\n').Select(l => l.Trim()).LastOrDefault(l => l.StartsWith("not usable:"));
                        why = line != null ? line.Substring("not usable:".Length).Trim() : "the check of its game data failed: " + (err.Result.Trim().Split('\n').LastOrDefault() ?? "") ;
                    }
                }
            }
            catch (Exception) { return null; }        // (the check could not run: the installer checks again before linking)
            lock (typeof(SharedData)) { checkedKey = key; checkedWhy = why; }
            return why;
        }

        /// <summary>(fix/0281) the last Relink found OpenSmash's game data damaged (shared_gamedata.py Damaged: data.arc read whole is not the
        /// build's own): its details (opensmash, game_version, sha256, expected_sha256, unverified_blocks, unverified_list); else null.
        /// The data is never used then: --play ends with 15 opensmash_data_damaged, the setup says the same (scripts/install.py).</summary>
        public static Dictionary<string, object> LastDamage;

        /// <summary>the map made again (shared_gamedata.py relink <build> [folder]): (true, update) or (false, why). Blocks ~2 s.</summary>
        public static Tuple<bool, string> Relink(string folder)
        {
            LastDamage = null;
            string py = Installer.Python;
            if (py == null || Core.Repo == null) return Tuple.Create(false, "the setup's Python is missing (run the setup again)");
            var psi = new ProcessStartInfo(py, "-u scripts\\shared_gamedata.py relink " + Installer.Q(Core.Build) + (folder != null ? " " + Installer.Q(folder) : ""))
            { WorkingDirectory = Core.Repo, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8 };
            ProcessEnv.Set(psi, "PYTHONIOENCODING", "utf-8");
            try
            {
                using (var p = Process.Start(psi))
                {
                    var err = p.StandardError.ReadToEndAsync();
                    string o = p.StandardOutput.ReadToEnd();
                    // (fix/launcher-0277) blocks OpenSmash could not confirm: make() reads all of data.arc (17 GB) before it links
                    string from = folder ?? LinkedFrom();
                    int wait = from != null && !UnverifiedRefused && Unverified(from) ? 900000 : 120000;
                    if (!p.WaitForExit(wait)) { try { p.Kill(); } catch { } return Tuple.Create(false, "the link took too long"); }
                    string line = o.Split('\n').Select(l => l.Trim()).LastOrDefault(l => l.StartsWith("{"));
                    Updater.Log("shared data relink (" + p.ExitCode + "): " + (line ?? o.Trim() + err.Result.Trim()));
                    var j = line == null ? null : new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(line);
                    if (j != null && j.TryGetValue("ok", out var ok) && ok is bool b && b) return Tuple.Create(true, j["version"] as string);
                    if (j != null && j.TryGetValue("damaged", out var dm)) LastDamage = dm as Dictionary<string, object>;      // (fix/0281)
                    return Tuple.Create(false, j != null && j.TryGetValue("why", out var w) ? w as string : (err.Result.Trim().Split('\n').LastOrDefault() ?? "unknown error"));
                }
            }
            catch (Exception e) { return Tuple.Create(false, e.Message); }
        }

        /// <summary>Arena's own copy of the game data (build\dump with romfs\data.arc), when there is one</summary>
        public static bool OwnDumpThere => File.Exists(Path.Combine(OwnDump, @"romfs\data.arc"));

        public static long OwnDumpBytes()
        {
            try { return new DirectoryInfo(OwnDump).EnumerateFiles("*", SearchOption.AllDirectories).Sum(f => f.Length); }
            catch { return 0; }
        }

        /// <summary>deletes build\dump: only while the link is in use and checked, and only that folder; never one that holds a link
        /// (a junction to another dump) or the folder the game reads. null when done, else why not.</summary>
        public static string DeleteOwnDump()
        {
            if (!InUse) return "the game does not read the shared data";
            string bad = Problem();
            if (bad != null) return "the shared data cannot be used now (" + bad + ")";
            if (Core.RomFS != null && Core.RomFS.StartsWith(OwnDump + "\\", StringComparison.OrdinalIgnoreCase)) return "the game reads that folder";
            var di = new DirectoryInfo(OwnDump);
            if (!di.Exists) return null;
            if ((di.Attributes & FileAttributes.ReparsePoint) != 0 || di.EnumerateFileSystemInfos("*", SearchOption.AllDirectories).Any(x => (x.Attributes & FileAttributes.ReparsePoint) != 0))
                return OwnDump + " holds a link to another folder: delete it by hand";
            di.Delete(true);
            Updater.Log("shared data: Arena's old copy " + OwnDump + " deleted (confirmed by the player)");
            return null;
        }
    }
}
