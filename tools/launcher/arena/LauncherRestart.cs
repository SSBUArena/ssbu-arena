// SPDX-License-Identifier: GPL-3.0-or-later
using System;
using System.IO;

namespace Arena
{
    /// <summary>(fix/launcher-show-null-0279) The launcher started again after its setup (MainWindow.Setup.cs RestartLauncher). A
    /// launcher crash report of 29/11 (0.2.78, the window thread, "the system cannot find the file specified" from
    /// Process.Start in RestartLauncher, 5 minutes after install.py ended well): this exe's own file was not there any more
    /// (moved, renamed or taken by an antivirus while the setup ran). Now the copies the install has are tried next
    /// (build\SSBU Arena.exe, the install's root), and with none of them there the launcher says so and stays open instead of
    /// crashing. SSBU_ARENA_RESTART_GUARD=0: as 0.2.78 (this exe, whatever happens).</summary>
    public static class LauncherRestart
    {
        public static bool Guard => Environment.GetEnvironmentVariable("SSBU_ARENA_RESTART_GUARD") != "0";

        /// <summary>The exe to start: me if it is there (or the guard is off), else the first of others that is; null: none.</summary>
        public static string Pick(string me, string[] others, Func<string, bool> exists)
        {
            if (!Guard || (me != null && exists(me))) return me;
            foreach (var o in others ?? new string[0])
                if (!string.IsNullOrEmpty(o) && exists(o)) return o;
            return null;
        }

        public static string[] Copies(string repo, string build) => new[]
        {
            build == null ? null : Path.Combine(build, "SSBU Arena.exe"),
            repo == null ? null : Path.Combine(repo, "SSBU Arena.exe"),
        };
    }
}
