// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/wine-0279) SSBU Arena under Wine (Linux / macOS: Wine, Proton, CrossOver, Bottles, Whisky): not supported. 0.2.78: 2 PCs,
// 6 reports, each failing later and unclearly ("The tools could not be prepared (exit code 0)" with a 3-byte bootstrap.log,
// a Mono / WPF crash "Class has open windows"). Wine's ntdll.dll exports wine_get_version (Windows' never does): found at the
// launcher's start, it says so in plain words and closes, before any window or setup step.
// SSBU_ARENA_WINE_CHECK=0: as 0.2.78 (no check). SSBU_ARENA_WINE=1: the player goes on anyway (told it is not supported).
// Test only: SSBU_ARENA_WINE_TEST=<version> acts as if Wine <version> was found. Tests: tools/launcher/arena_tests.
using System;
using System.Runtime.InteropServices;

namespace Arena
{
    public static class WineCheck
    {
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandleW(string name);
        [DllImport("kernel32.dll", CharSet = CharSet.Ansi, ExactSpelling = true)] static extern IntPtr GetProcAddress(IntPtr module, string name);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int MessageBoxW(IntPtr owner, string text, string caption, uint type);

        public static bool On => Environment.GetEnvironmentVariable("SSBU_ARENA_WINE_CHECK") != "0";

        /// <summary>the module's export, or IntPtr.Zero (the module not loaded, or no such export)</summary>
        public static IntPtr Export(string module, string name)
        {
            try
            {
                IntPtr m = GetModuleHandleW(module);
                return m == IntPtr.Zero ? IntPtr.Zero : GetProcAddress(m, name);
            }
            catch { return IntPtr.Zero; }
        }

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate IntPtr GetVersionFn();

        /// <summary>Wine's version ("9.0", or "?" when it does not say), or null: not Wine (or the check off)</summary>
        public static string Version()
        {
            if (!On) return null;
            string test = Environment.GetEnvironmentVariable("SSBU_ARENA_WINE_TEST");
            if (!string.IsNullOrEmpty(test)) return test;
            IntPtr f = Export("ntdll.dll", "wine_get_version");
            if (f == IntPtr.Zero) return null;
            try
            {
                IntPtr s = Marshal.GetDelegateForFunctionPointer<GetVersionFn>(f)();
                string v = s == IntPtr.Zero ? null : Marshal.PtrToStringAnsi(s);
                return string.IsNullOrEmpty(v) ? "?" : v;
            }
            catch { return "?"; }
        }

        public static string Message(string version) =>
            "SSBU Arena does not run under Wine" + (version != "?" ? " (Wine " + version + " was found)" : "") + ", nor Proton, CrossOver or other Wine-based layers.\n\n" +
            "It needs Windows 10 or 11, 64-bit: its setup, its tools and the game itself use parts of Windows that Wine does not have, " +
            "so it would stop later with unclear errors.\n\nOn Linux (and, as a first test, on Apple Silicon Macs) SSBU Arena can be built natively from its sources, " +
            "without Wine: see BUILDING_LINUX.md and BUILDING_MAC.md on its GitHub page.";

        /// <summary>at the launcher's start: false = Wine found and the launcher must close (the player was told)</summary>
        public static bool StartOk(Action<string> log)
        {
            string v = Version();
            if (v == null) return true;
            bool anyway = Environment.GetEnvironmentVariable("SSBU_ARENA_WINE") == "1";
            try { log?.Invoke("Wine " + v + " found (ntdll wine_get_version): not supported" + (anyway ? "; SSBU_ARENA_WINE=1: going on anyway" : ", the launcher closes")); } catch { }
            const uint MB_OK = 0, MB_ICONWARNING = 0x30, MB_ICONERROR = 0x10;
            try { MessageBoxW(IntPtr.Zero, Message(v) + (anyway ? "\n\n(SSBU_ARENA_WINE=1: it goes on anyway; expect errors.)" : ""), "SSBU Arena - not supported", MB_OK | (anyway ? MB_ICONWARNING : MB_ICONERROR)); } catch { }
            return anyway;
        }
    }
}
