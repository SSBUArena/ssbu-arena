// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/wine-0279) tests of tools/launcher/arena/WineCheck.cs (on Windows: no Wine; the lookup itself and the switches)
using System;

namespace Arena.Tests
{
    static partial class Program
    {
        static void WineTests()
        {
            Check(WineCheck.Export("ntdll.dll", "wine_get_version") == IntPtr.Zero, "Windows' ntdll has no wine_get_version");
            Check(WineCheck.Export("kernel32.dll", "GetTickCount") != IntPtr.Zero, "the export lookup finds a real export");
            Check(WineCheck.Export("not_a_module_0279.dll", "x") == IntPtr.Zero, "a module that is not loaded: nothing");
            Check(WineCheck.Version() == null, "this PC: not Wine");
            Environment.SetEnvironmentVariable("SSBU_ARENA_WINE_TEST", "9.0");
            Check(WineCheck.Version() == "9.0", "SSBU_ARENA_WINE_TEST=9.0 acts as Wine 9.0");
            Environment.SetEnvironmentVariable("SSBU_ARENA_WINE_CHECK", "0");
            Check(WineCheck.Version() == null, "SSBU_ARENA_WINE_CHECK=0: no check (as 0.2.78)");
            Environment.SetEnvironmentVariable("SSBU_ARENA_WINE_CHECK", null);
            Environment.SetEnvironmentVariable("SSBU_ARENA_WINE_TEST", null);
            string m = WineCheck.Message("9.0");
            Check(m.Contains("does not run under Wine") && m.Contains("Wine 9.0") && m.Contains("Windows 10 or 11"), "the message says what and why");
            Check(!WineCheck.Message("?").Contains("(Wine ?"), "an unknown version is not printed as ?");
        }
    }
}
