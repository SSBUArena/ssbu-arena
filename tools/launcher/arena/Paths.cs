// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/root-path-0279) folder paths without their trailing backslash, except a drive's root. "D:" is not the top of drive D: but
// the current folder of drive D, so Path.Combine("D:", @"characters\competitive") gives "D:characters\competitive": a launcher
// at the top of a drive logged "D:characters\competitive missing" (0.2.78, 1 report). Tests: tools/launcher/arena_tests.
using System;
using System.IO;
using System.Linq;

namespace Arena
{
    public static class Paths
    {
        /// <summary>SSBU_ARENA_ROOT_PATH=0: as 0.2.78 (every trailing backslash cut, "D:\" became "D:")</summary>
        public static bool RootFix => Environment.GetEnvironmentVariable("SSBU_ARENA_ROOT_PATH") != "0";

        /// <summary>the folder without its trailing backslash(es); a drive's root keeps its own ("D:\", "D:\\" -> "D:\")</summary>
        public static string DirNoSlash(string p)
        {
            if (p == null) return null;
            string t = p.TrimEnd('\\');
            return t.Length == 2 && t[1] == ':' && RootFix ? t + "\\" : t;
        }

        /// <summary>the save folder read from launcher.ini. Up to 0.2.92 the file was written as ASCII, so in the folder of a Windows user
        /// with an accent in the name "Mu(n with tilde)oz" came back as "Mu?oz" at the second start and PLAY stopped with "The save folder ... cannot be
        /// written (Illegal characters in path)" (code 41). "?" cannot be in a Windows path: it stands for the lost letter. The default folder
        /// when that is what was written; else the folder on the disk that fits, when there is exactly one; else the default folder.</summary>
        public static string Repair(string saved, string def)
        {
            if (string.IsNullOrEmpty(saved)) return def;
            if (saved.IndexOf('?') < 0) return saved;
            if (Fits(def, saved)) return def;
            try
            {
                var parts = saved.Split('\\');
                if (parts[0].Length != 2 || parts[0][1] != ':') return def;
                string at = parts[0] + "\\";
                foreach (var part in parts.Skip(1).Where(x => x != ""))
                {
                    if (part.IndexOf('?') < 0) { at = Path.Combine(at, part); continue; }
                    var found = Directory.GetDirectories(at).Where(d => Fits(Path.GetFileName(d), part)).Take(2).ToArray();
                    if (found.Length != 1) return def;
                    at = found[0];
                }
                return at;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is ArgumentException || e is NotSupportedException) { return def; }
        }

        /// <summary>written as ASCII, "real" gives "ascii": the same text with "?" where a letter is not ASCII</summary>
        static bool Fits(string real, string ascii)
        {
            if (real == null || real.Length != ascii.Length) return false;
            for (int i = 0; i < real.Length; i++)
                if (real[i] > 127 ? ascii[i] != '?' : char.ToUpperInvariant(real[i]) != char.ToUpperInvariant(ascii[i])) return false;
            return true;
        }
    }
}
