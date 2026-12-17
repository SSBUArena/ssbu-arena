// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/shader-load-auto) shader_load = automatic: what PLAY writes to graphics.ini (Core.ShaderLoadValue). Kept out of Core.cs so
// tools/launcher/arena_tests can check the rule without the rest of the launcher.
//   start   every shader in memory before the first frame (no first-use hitch; ~2.9 GB more at the peak, measured 2026-10-30)
//   loading only the match's fighters and stage, as the match loads (one pause of ~1.3 s; the same frame times in the fight)
// 0.2.19 chose start on any PC with more than 16 GB of RAM installed. On a 32 GB PC whose other programs held 38.6 GB of commit
// (2026-12-17) the game reached ~10.5 GB private before its first match with start and the rollback ring's first save then
// found 525 / 1077 MB of free commit: rollback off for the match (r1_state.c). The rule now also asks for free commit at PLAY:
// the game's peak with start (~13.6 GB measured there) + the ring's first save (~2.6 GB) + the 1 GB it leaves for the game,
// rounded up to 18 GB. Below that, loading. Free commit not readable: start, as before.
using System;
using System.Runtime.InteropServices;

namespace Arena
{
    public static class ShaderLoadAuto
    {
        public const long StartMinRamMb = 16L * 1024;           // more than this installed (0.2.19)
        public const double StartMinFreeCommitMb = 18 * 1024;   // and at least this free at PLAY (RAM + page file)

        /// <summary>"start" or "loading". installedMb &lt;= 0: not known (start, as 0.2.19 did); freeCommitMb &lt; 0: not known (the RAM rule alone)</summary>
        public static string Pick(long installedMb, double freeCommitMb)
        {
            if (installedMb > 0 && installedMb <= StartMinRamMb) return "loading";
            if (freeCommitMb >= 0 && freeCommitMb < StartMinFreeCommitMb) return "loading";
            return "start";
        }

        [StructLayout(LayoutKind.Sequential)]
        struct MemoryStatusEx
        {
            public uint Length, MemoryLoad;
            public ulong TotalPhys, AvailPhys, TotalPageFile, AvailPageFile, TotalVirtual, AvailVirtual, AvailExtendedVirtual;
        }
        [DllImport("kernel32.dll", SetLastError = true)] static extern bool GlobalMemoryStatusEx(ref MemoryStatusEx m);

        /// <summary>the PC's free commit now (RAM + page file, MB), as the game's ring checks it; -1 when not known</summary>
        public static double FreeCommitMb()
        {
            try
            {
                var m = new MemoryStatusEx { Length = (uint)Marshal.SizeOf(typeof(MemoryStatusEx)) };
                return GlobalMemoryStatusEx(ref m) ? m.AvailPageFile / 1048576.0 : -1;
            }
            catch { return -1; }
        }
    }
}
