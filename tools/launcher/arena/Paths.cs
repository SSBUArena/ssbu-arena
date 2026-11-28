// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/root-path-0279) folder paths without their trailing backslash, except a drive's root. "D:" is not the top of drive D: but
// the current folder of drive D, so Path.Combine("D:", @"characters\competitive") gives "D:characters\competitive": a launcher
// at the top of a drive logged "D:characters\competitive missing" (0.2.78, 1 report). Tests: tools/launcher/arena_tests.
using System;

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
    }
}
