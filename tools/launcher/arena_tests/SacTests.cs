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
        }
    }
}
