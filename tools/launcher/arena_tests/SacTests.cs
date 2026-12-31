// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/0290-install) tests of tools/launcher/arena/SmartAppControl.cs: 0xC0E90002 recognised, the warning only when SAC blocks
using System;

namespace Arena.Tests
{
    static partial class Program
    {
        static void SacTests()
        {
            int Code(uint u) => unchecked((int)u);
            Check(SmartAppControl.IsBlocked(Code(0xC0E90002)), "0xC0E90002 is Smart App Control's block");
            Check(!SmartAppControl.IsBlocked(Code(0xC0000005)) && !SmartAppControl.IsBlocked(0) && !SmartAppControl.IsBlocked(null), "other exits are not");
            Check(ExitCodes.Describe(Code(0xC0E90002)).StartsWith("0xC0E90002 STATUS_SYSTEM_INTEGRITY_POLICY_VIOLATION (Smart App Control"), "description: " + ExitCodes.Describe(Code(0xC0E90002)));
            Check(ExitCodes.ShouldReport(Code(0xC0E90002), false, true), "0xC0E90002 still sends its exit report");
            string help = SmartAppControl.BlockedHelp(Code(0xC0E90002));
            Check(help != null && help.Contains("0xC0E90002") && help.Contains("App & browser control") && help.Contains("Off"), "the message says where to turn it off");
            Check(SmartAppControl.BlockedHelp(Code(0xC0000409)) == null && SmartAppControl.BlockedHelp(null) == null, "no message for another exit");
            Check(SmartAppControl.WarnBefore(1, true) != null && SmartAppControl.WarnBefore(1, true).Contains("setup"), "state 1 (on): warned before the setup");
            Check(SmartAppControl.WarnBefore(1, false) != null, "state 1 (on): warned before PLAY");
            foreach (int? s in new int?[] { 0, 2, null, 7 })
                Check(SmartAppControl.WarnBefore(s, true) == null && SmartAppControl.WarnBefore(s, false) == null, "no warning for state " + (s?.ToString() ?? "none"));
            Check(SmartAppControl.Describe(1) == "on" && SmartAppControl.Describe(2) == "evaluation" && SmartAppControl.Describe(0) == "off" && SmartAppControl.Describe(null) == "unknown", "state names");
            string was = Environment.GetEnvironmentVariable("SSBU_ARENA_SAC_STATE");
            try
            {
                Environment.SetEnvironmentVariable("SSBU_ARENA_SAC_STATE", "1");
                Check(SmartAppControl.ReadState() == 1, "SSBU_ARENA_SAC_STATE overrides the registry");
                Environment.SetEnvironmentVariable("SSBU_ARENA_SAC_STATE", null);
                int? real = SmartAppControl.ReadState();      // (this PC's: read only, any value)
                Check(real == null || real >= 0, "the registry read does not throw (this PC: " + SmartAppControl.Describe(real) + ")");
            }
            finally { Environment.SetEnvironmentVariable("SSBU_ARENA_SAC_STATE", was); }
            PythonSetupTests();
        }

        /// <summary>PythonSetup.cs (the private Python without bootstrap.ps1): its pins are bootstrap.ps1's, the ._pth edit.
        /// SSBU_ARENA_PYSETUP_ROOT=<a scratch folder with requirements.txt>: a real run there (downloads about 100 MB).</summary>
        static void PythonSetupTests()
        {
            string dir = AppDomain.CurrentDomain.BaseDirectory, ps = null;
            for (int i = 0; i < 8 && dir != null && ps == null; i++, dir = System.IO.Path.GetDirectoryName(dir))
                if (System.IO.File.Exists(System.IO.Path.Combine(dir, @"scripts\bootstrap.ps1"))) ps = System.IO.Path.Combine(dir, @"scripts\bootstrap.ps1");
            Check(ps != null, "scripts\\bootstrap.ps1 found above the tests");
            if (ps != null)
            {
                string t = System.IO.File.ReadAllText(ps);
                Check(t.Contains("$pyVersion = '" + PythonSetup.PyVersion + "'"), "pin: Python version as bootstrap.ps1");
                Check(t.Contains("$embedSha = '" + PythonSetup.EmbedSha + "'"), "pin: embeddable package's SHA-256 as bootstrap.ps1");
                Check(t.Contains("$pipName = '" + PythonSetup.PipName + "'") && t.Contains("$pipUrl = '" + PythonSetup.PipUrl + "'"), "pin: pip wheel as bootstrap.ps1");
                Check(t.Contains("$pipSha = '" + PythonSetup.PipSha + "'"), "pin: pip's SHA-256 as bootstrap.ps1");
                Check(t.Contains("\"" + PythonSetup.ImportCheck + "\""), "the import check as bootstrap.ps1");
                Check(t.Contains("\"" + PythonSetup.ScriptDirPth + "\""), "the script-folder .pth line as bootstrap.ps1");
                Check(PythonSetup.EmbedUrl == "https://www.python.org/ftp/python/3.13.16/python-3.13.16-embed-amd64.zip", "embeddable URL");
            }
            Check(PythonSetup.EnableSite("python313.zip\r\n.\r\n\r\n# Uncomment to run site.main() automatically\r\n#import site\r\n")
                  == "python313.zip\r\n.\r\n\r\n# Uncomment to run site.main() automatically\r\nimport site\r\n", "._pth: import site switched on, the rest kept");
            Check(PythonSetup.EnableSite("a\n  # import site\n") == "a\r\nimport site\r\n", "._pth: an indented '# import site' too");
            Check(!PythonSetup.Works(dir ?? ".", @"C:\no such folder\python.exe"), "a Python that does not start does not work (no exception)");
            string root = Environment.GetEnvironmentVariable("SSBU_ARENA_PYSETUP_ROOT");
            if (!string.IsNullOrEmpty(root))
            {
                var sw = System.Diagnostics.Stopwatch.StartNew();
                string py = PythonSetup.Prepare(root, l => Console.WriteLine("  | " + l));
                Check(System.IO.File.Exists(py) && System.IO.File.ReadAllText(System.IO.Path.Combine(root, @"build\python_path.txt")).Trim() == py,
                      "real run: the private Python is there and build\\python_path.txt names it (" + Math.Round(sw.Elapsed.TotalSeconds) + " s)");
            }
        }
    }
}
