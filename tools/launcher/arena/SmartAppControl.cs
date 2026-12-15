// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/0290-install) Windows 11's Smart App Control (SAC) and the game. SAC lets only signed or "known good" programs and DLLs
// run, and our game and its DLLs are built on the player's PC: SAC stops the game in Windows' loader, before its main, with
// exit code 0xC0E90002 (STATUS_SYSTEM_INTEGRITY_POLICY_VIOLATION) and an empty game.log (0.2.89: 6 reports from 3 PCs, after
// 22-63 s). SAC has no exception for one program or folder: the only way to play is to turn it off.
// Its state: HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy, VerifiedAndReputablePolicyState (DWORD): 0 off, 1 on (it blocks),
// 2 evaluation (it watches only, and may turn itself on later). The launcher says so before the setup and before PLAY (once per
// launcher start) when it is on, and in plain words after a game ended with 0xC0E90002.
// SSBU_ARENA_SAC_CHECK=0: no check before the setup / PLAY (the message after 0xC0E90002 stays). SSBU_ARENA_SAC_STATE=<n>: the
// state as if read from the registry (tests). Tests: tools/launcher/arena_tests (SacTests.cs).
using System;

namespace Arena
{
    public static class SmartAppControl
    {
        public const uint BlockedCode = 0xC0E90002;
        public const string RegistryKey = @"SYSTEM\CurrentControlSet\Control\CI\Policy";
        public const string RegistryValue = "VerifiedAndReputablePolicyState";

        /// <summary>the registry's value, or null when there is none (Windows 10, Windows 11 before 22H2) or it cannot be read</summary>
        public static int? ReadState()
        {
            string forced = Environment.GetEnvironmentVariable("SSBU_ARENA_SAC_STATE");
            if (!string.IsNullOrEmpty(forced)) return int.TryParse(forced.Trim(), out int f) ? f : (int?)null;
            try
            {
                using (var k = Microsoft.Win32.RegistryKey.OpenBaseKey(Microsoft.Win32.RegistryHive.LocalMachine, Microsoft.Win32.RegistryView.Registry64).OpenSubKey(RegistryKey))
                {
                    object v = k?.GetValue(RegistryValue);
                    if (v is int i) return i;
                    if (v != null && int.TryParse(v.ToString(), out int j)) return j;
                }
            }
            catch { }
            return null;
        }

        /// <summary>"on", "evaluation", "off", or "unknown" (no value, or one we do not know)</summary>
        public static string Describe(int? state) => state == 1 ? "on" : state == 2 ? "evaluation" : state == 0 ? "off" : "unknown";

        /// <summary>SAC blocks programs now (state 1)</summary>
        public static bool Blocks(int? state) => state == 1;

        /// <summary>the check before the setup / PLAY is on (SSBU_ARENA_SAC_CHECK=0: off)</summary>
        public static bool CheckOn => Environment.GetEnvironmentVariable("SSBU_ARENA_SAC_CHECK") != "0";

        /// <summary>the game ended because SAC (or another App Control policy) blocked it or one of its DLLs</summary>
        public static bool IsBlocked(int? exitCode) => exitCode.HasValue && unchecked((uint)exitCode.Value) == BlockedCode;

        public const string HowToOff =
            "Open Windows Security > App & browser control > Smart App Control settings, and choose Off. " +
            "Smart App Control has no exception for a single program, so this is the only way. " +
            "Note: on some versions of Windows it cannot be turned on again without reinstalling Windows.";

        /// <summary>after a game that ended with 0xC0E90002</summary>
        public static string BlockedHelp(int? exitCode) => !IsBlocked(exitCode) ? null :
            "Windows stopped the game before it could start (exit code 0xC0E90002): Smart App Control, or another Windows App Control " +
            "policy, blocked the game or one of its files. The game is built on your PC, so Windows does not know it and Smart App " +
            "Control will block it every time. " + HowToOff + " Then press PLAY again.";

        /// <summary>before the setup or PLAY: null unless SAC blocks programs on this PC now</summary>
        public static string WarnBefore(int? state, bool setup) => !Blocks(state) ? null :
            "Smart App Control is on in Windows. It blocks programs that Windows does not know, and SSBU Arena's game is built on " +
            "your PC: " + (setup ? "the setup can stop, or the game will not start once it is built" : "the game will not start") +
            " (exit code 0xC0E90002). " + HowToOff;
    }
}
