// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/launcher-show-null-0279) tests of tools/launcher/arena/ShowSignal.cs: the "show" signal with no application
using System;

namespace Arena.Tests
{
    static partial class Program
    {
        static void ShowTests()
        {
            int calls = 0;
            Check(ShowSignal.Forward("app", a => calls++) && calls == 1, "an application: forwarded once");
            Check(!ShowSignal.Forward<string>(null, a => { calls++; var n = a.Length; }) && calls == 1, "no application: left, not called");
            Check(!ShowSignal.Forward("app", a => { throw new InvalidOperationException("dispatcher shut down"); }), "a dispatcher that refuses: left");
            Environment.SetEnvironmentVariable("SSBU_ARENA_SHOW_GUARD", "0");
            bool threw = false;
            try { ShowSignal.Forward<string>(null, a => { var n = a.Length; }); } catch (NullReferenceException) { threw = true; }
            Check(threw, "SSBU_ARENA_SHOW_GUARD=0: the null goes through, as 0.2.78");
            Environment.SetEnvironmentVariable("SSBU_ARENA_SHOW_GUARD", null);

            // LauncherRestart.cs: the exe started again after the setup
            var have = new System.Collections.Generic.HashSet<string>(StringComparer.OrdinalIgnoreCase) { @"D:\A\SSBU Arena.exe", @"D:\A\build\SSBU Arena.exe" };
            var copies = LauncherRestart.Copies(@"D:\A", @"D:\A\build");
            Check(LauncherRestart.Pick(@"D:\A\SSBU Arena.exe", copies, have.Contains) == @"D:\A\SSBU Arena.exe", "restart: this exe when it is there");
            Check(LauncherRestart.Pick(@"C:\Downloads\SSBU Arena.exe", copies, have.Contains) == @"D:\A\build\SSBU Arena.exe", "restart: this exe gone, build's copy");
            Check(LauncherRestart.Pick(@"C:\Downloads\SSBU Arena.exe", LauncherRestart.Copies(null, null), have.Contains) == null, "restart: no copy, none (said, not a crash)");
            Environment.SetEnvironmentVariable("SSBU_ARENA_RESTART_GUARD", "0");
            Check(LauncherRestart.Pick(@"C:\Downloads\SSBU Arena.exe", copies, have.Contains) == @"C:\Downloads\SSBU Arena.exe", "SSBU_ARENA_RESTART_GUARD=0: this exe, as 0.2.78");
            Environment.SetEnvironmentVariable("SSBU_ARENA_RESTART_GUARD", null);
        }
    }
}
