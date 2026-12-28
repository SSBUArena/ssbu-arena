// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/uninstall-0281) what --uninstall removes: only what is SSBU Arena's (OsActions.Uninstall). 0.2.81's first candidates removed
// the whole install folder and the whole build folder: an install made right in Downloads (before 0.2.77 the normal case, still
// possible with "Keep it here"), an exe put in D:\Games beside other games, or a build folder chosen among other files lost
// everything else in that folder, without the recycle bin (review of 0.2.81, point 1).
//   - The install folder: its entries are sorted by name. The release's sources (the top-level names of build\update_manifest.json,
//     else the release tree's own list), what the setup and the launcher make at the top (build, deps, build_location.txt, ...)
//     and the exe itself are SSBU Arena's. A folder with only those (and not one of the user's own folders: Downloads, Desktop,
//     Documents, OneDrive, ...) is "dedicated": removed whole, as before. Otherwise it is "shared": the made entries are removed
//     whole, the sources file by file (only a file the manifest lists with the same SHA-256, or one the setup generates there),
//     folders of the sources only when they end up empty; everything else stays (not_arena) and so does the folder itself.
//   - The build folder when it is elsewhere (build_location.txt): the names the setup, the game and the launcher write there.
//     Only those are removed; the folder itself only when nothing else is in it (and it is not one of the user's own folders).
// Pure (System.IO only): tools/launcher/arena_tests checks it on made-up folders.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Web.Script.Serialization;

namespace Arena
{
    public sealed class UninstallPlan
    {
        /// <summary>the folder looked at</summary>
        public string Dir;
        /// <summary>the folder holds something that is not SSBU Arena's, or is one of the user's own folders: never removed itself</summary>
        public bool Shared;
        /// <summary>entries removed whole (a folder with all it holds; a link as a link)</summary>
        public readonly List<string> Whole = new List<string>();
        /// <summary>single files of the sources removed one by one (a shared install folder)</summary>
        public readonly List<string> Files = new List<string>();
        /// <summary>folders of the sources removed when they end up empty (deepest first)</summary>
        public readonly List<string> Folders = new List<string>();
        /// <summary>what stays because it is not SSBU Arena's (entries at the top, or files inside the sources' folders)</summary>
        public readonly List<string> NotArena = new List<string>();

        /// <summary>the top-level entries this plan removes or empties (Whole, and the sources' folders it takes files from)</summary>
        public List<string> Entries()
        {
            var top = new List<string>(Whole);
            foreach (var f in Files.Concat(Folders))
            {
                string t = TopOf(f);
                if (t != null && !top.Contains(t, StringComparer.OrdinalIgnoreCase)) top.Add(t);
            }
            top.Sort(StringComparer.OrdinalIgnoreCase);
            return top;
        }

        string TopOf(string p)
        {
            if (p == null || !p.StartsWith(Dir + "\\", StringComparison.OrdinalIgnoreCase)) return null;
            string rel = p.Substring(Dir.Length + 1);
            int cut = rel.IndexOf('\\');
            return Path.Combine(Dir, cut < 0 ? rel : rel.Substring(0, cut));
        }

        static readonly StringComparer Ci = StringComparer.OrdinalIgnoreCase;

        /// <summary>the top of the release's sources (git ls-tree of 0.2.81): used when build\update_manifest.json is missing, and to tell
        /// a dedicated folder</summary>
        public static readonly string[] TreeTop = { ".gitattributes", ".github", ".gitignore", ".recomp.json", "BUILDING.md", "BUILDING_LINUX.md", "BUILDING_MAC.md",
            "CONTRIBUTING.md", "CREDITS.md", "Install SSBU.bat", "LICENSE", "Play SSBU.bat", "README.md", "docs", "docs_for_opensmash", "fighter_sdk", "media", "mods",
            "plan", "play.sh", "play_mac.sh", "requirements.txt", "runtime", "scripts", "tests", "tools" };

        /// <summary>made at the top of an install by the setup (install.py, setup.py, bootstrap.ps1), the scripts and the launcher: always
        /// SSBU Arena's, removed whole also from a shared folder</summary>
        public static readonly string[] MadeTop = { "build", "build-linux", "build-macos", "deps", "build_location.txt", "launcher_update.log", "launcher_crash.log" };

        /// <summary>a developer's or an old install's own names (.gitignore): they make a folder no less dedicated, but in a shared folder
        /// they are not removed (a "config", "cache" or "dist" there may be the player's)</summary>
        static readonly string[] OtherTop = { "config", "cache", "dist", "build_release", "build_glslang_mt", "sd", "__pycache__", "fighters", "shader_cache" };

        /// <summary>files the setup generates inside the sources' folders (.gitignore): not in the manifest, SSBU Arena's all the same</summary>
        static readonly HashSet<string> GenFiles = new HashSet<string>(new[] {
            "runtime/sdklift_gen.c", "runtime/sdkdata.c", "runtime/sdklift_install.h", "runtime/zstd_gen.c", "runtime/nro_registry.c", "runtime/fake_whitelist.h",
            "runtime/fake_openlist.h", "tools/lifter/difftest_gen.c", "tools/lifter/eh_tests.h", "tools/lifter/quad_tests.h", "fighter_sdk/include/lua_const.h",
            "fighter_sdk/include/lua_bind.h", "fighter_sdk/src/fs_syms.inc", "fighter_sdk/tools/census_all.json", "media/loading_kirby.png" }, Ci);
        static readonly string[] GenDirs = { "media/sources/", "fighter_sdk/tools/out/" };

        /// <summary>what the setup, the game and the launcher write in a build folder (setup.py, install.py, run.py, shared_gamedata.py,
        /// update.py, the launcher): removed from a build folder that is not inside the install</summary>
        public static readonly string[] BuildNames = {
            // folders
            "avatars", "benchmark", "binaries", "cache", "characters", "competitive_work", "config", "crash_reports", "downloads", "dump", "dump.part",
            "dump_shared", "logs", "nsz_cache", "probe", "replay_assets", "runtime", "saves", "stages", "sysdata", "update_backup", "web_stock", "work",
            // files
            "state.json", "install_state.json", "files.sha256", "made_from.json", "shared_from.json", "project_folder.txt", "changelog.json", "python_path.txt",
            "update_manifest.json", "update_pending.txt", "game.log", "prepare.log", "bootstrap.log", "launcher_update.log", "launcher_crash.log",
            "game_move.json", "game_move.json.tmp", "update_last.log", "update_sources.log", "load_test.log", "replay_assets.log", "crash_test_entry.txt", "crash_test_log.txt",
            "SSBU Arena.exe", "SSBU Arena.exe.config", "SSBU Arena.exe.old", "SSBU Arena.exe.new", "SSBU Arena RP.exe", "Avvia SSBU.bat", "Launcher.ps1" };
        static readonly string[] BuildPrefixes = { "userdata", "selftest_userdata" };

        /// <summary>a move from 13.0.2 / 13.0.4 that has not ended (scripts/game_move.py): the old unpacked game set aside, and "next" and
        /// "old_game" only when what is in them is the setup's (another folder may have such a name)</summary>
        static bool MoveLeft(string p)
        {
            string n = Name(p);
            if (System.Text.RegularExpressions.Regex.IsMatch(n, @"^dump\.old_13\.0\.[24](_\d+)?$", System.Text.RegularExpressions.RegexOptions.IgnoreCase)) return true;
            return (Ci.Equals(n, "next") || Ci.Equals(n, "old_game")) && IsDir(p) && !IsLink(p) &&
                   (File.Exists(Path.Combine(p, "state.json")) || File.Exists(Path.Combine(p, "ready.txt")) || File.Exists(Path.Combine(p, @"work\ssbu_native.exe")));
        }

        static string Name(string p) => Path.GetFileName(p.TrimEnd('\\'));
        static bool Same(string a, string b) => a != null && b != null && string.Equals(a, b, StringComparison.OrdinalIgnoreCase);

        static List<string> Top(string dir)
        {
            var l = Directory.EnumerateFileSystemEntries(dir).Select(e => e.TrimEnd('\\')).ToList();
            l.Sort(Ci);
            return l;
        }

        static bool IsLink(string p) { try { return (File.GetAttributes(p) & FileAttributes.ReparsePoint) != 0; } catch { return false; } }
        static bool IsDir(string p) { try { return (File.GetAttributes(p) & FileAttributes.Directory) != 0; } catch { return false; } }

        /// <summary>build\update_manifest.json's files (relative path with '/' -> SHA-256), or null</summary>
        public static Dictionary<string, string> Manifest(string root)
        {
            try
            {
                var m = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(root, @"build\update_manifest.json")));
                if (!(m.TryGetValue("files", out var fo) && fo is Dictionary<string, object> files)) return null;
                var d = new Dictionary<string, string>(Ci);
                foreach (var kv in files) if (kv.Value is string s && kv.Key.Length > 0) d[kv.Key.Replace('\\', '/')] = s;
                return d.Count > 0 ? d : null;
            }
            catch { return null; }
        }

        static string Sha(string f)
        {
            try { using (var s = File.OpenRead(f)) using (var h = SHA256.Create()) return string.Concat(h.ComputeHash(s).Select(x => x.ToString("x2"))); }
            catch { return null; }
        }

        /// <summary>the install folder. root: full path, no '\' at the end; self: this exe (null: none), never in the plan (it is removed
        /// after this process ends); userFolder: root is one of the user's own folders (InstallFolder.ShellFolder)</summary>
        public static UninstallPlan ForRoot(string root, string self, bool userFolder)
        {
            var p = new UninstallPlan { Dir = root };
            var manifest = Manifest(root);
            var tree = new HashSet<string>(TreeTop, Ci);
            if (manifest != null) foreach (var rel in manifest.Keys) tree.Add(rel.Split('/')[0]);
            var made = new HashSet<string>(MadeTop, Ci);
            var other = new HashSet<string>(OtherTop, Ci);
            bool IsSelf(string e) => Same(e, self);
            bool Spare(string e) => self != null && (Same(e, self + ".old") || Same(e, self + ".new"));      // (Updater.ReplaceLauncher)
            bool Known(string n) => tree.Contains(n) || made.Contains(n) || other.Contains(n) || n.StartsWith("userdata", StringComparison.OrdinalIgnoreCase);
            var top = Top(root);
            p.Shared = userFolder || top.Any(e => !IsSelf(e) && !Spare(e) && !Known(Name(e)));
            foreach (var e in top)
            {
                string n = Name(e);
                if (IsSelf(e)) continue;
                if (!p.Shared || Spare(e) || made.Contains(n)) { p.Whole.Add(e); continue; }
                if (!tree.Contains(n) || manifest == null) { p.NotArena.Add(e); continue; }       // (no manifest: the sources cannot be told apart)
                if (IsLink(e)) { p.NotArena.Add(e); continue; }
                if (!IsDir(e))
                {
                    if (manifest.TryGetValue(n, out var want) && Same(Sha(e), want)) p.Files.Add(e);
                    else p.NotArena.Add(e);
                    continue;
                }
                Sources(p, root, e, manifest);
            }
            return p;
        }

        /// <summary>a folder of the sources in a shared install folder: its files that are SSBU Arena's, its folders when they end empty</summary>
        static void Sources(UninstallPlan p, string root, string dir, Dictionary<string, string> manifest)
        {
            bool all = true;
            foreach (var e in Top(dir))
            {
                string rel = e.Substring(root.Length + 1).Replace('\\', '/');
                if (IsLink(e)) { p.NotArena.Add(e); all = false; continue; }
                if (IsDir(e))
                {
                    if (Name(e).Equals("__pycache__", StringComparison.OrdinalIgnoreCase) || GenDirs.Any(g => (rel + "/").StartsWith(g, StringComparison.OrdinalIgnoreCase)))
                    { p.Whole.Add(e); continue; }
                    int before = p.NotArena.Count;
                    Sources(p, root, e, manifest);
                    if (p.NotArena.Count != before) all = false;
                    continue;
                }
                if (GenFiles.Contains(rel) || rel.EndsWith(".pyc", StringComparison.OrdinalIgnoreCase)) { p.Files.Add(e); continue; }
                if (manifest.TryGetValue(rel, out var want) && Same(Sha(e), want)) { p.Files.Add(e); continue; }
                p.NotArena.Add(e);
                all = false;
            }
            if (all) p.Folders.Add(dir);       // (after its own folders: deepest first)
        }

        /// <summary>the build folder when it is not inside the install (build_location.txt). build: full path, no '\' at the end</summary>
        public static UninstallPlan ForBuild(string build, string self, bool userFolder)
        {
            var p = new UninstallPlan { Dir = build };
            var names = new HashSet<string>(BuildNames, Ci);
            bool Known(string n) => names.Contains(n) || BuildPrefixes.Any(x => n.StartsWith(x, StringComparison.OrdinalIgnoreCase));
            var top = Top(build);
            p.Shared = userFolder || top.Any(e => !Same(e, self) && !Known(Name(e)) && !MoveLeft(e));
            foreach (var e in top)
            {
                if (Same(e, self)) continue;
                if (Known(Name(e)) || MoveLeft(e)) p.Whole.Add(e);
                else p.NotArena.Add(e);
            }
            return p;
        }
    }
}
