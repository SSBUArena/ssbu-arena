// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/exit-report-0279) tests of tools/launcher/arena/ExitCodes.cs: which game exits send an exit report
using System;

namespace Arena.Tests
{
    static partial class Program
    {
        static void ExitTests()
        {
            int Code(uint u) => unchecked((int)u);
            Check(!ExitCodes.ShouldReport(0, false, true), "a normal quit (0) never reports");
            Check(!ExitCodes.ShouldReport(0, true, true), "a normal quit with an old crash file: no exit report");
            foreach (int small in new[] { 1, 2, 5, 6, 7, 9, 97, 98, 99 })
                Check(!ExitCodes.Abnormal(small), "the game's own exit code " + small + " (after its message) is not abnormal");
            Check(ExitCodes.ShouldReport(Code(0xC0000409), false, true), "fast-fail 0xC0000409 without a crash file reports");
            Check(ExitCodes.ShouldReport(Code(0xC0000374), false, true), "heap corruption reports");
            Check(ExitCodes.ShouldReport(Code(0xC00000FD), false, true), "stack overflow reports");
            Check(ExitCodes.ShouldReport(3, false, true), "abort() (3) reports");
            Check(!ExitCodes.ShouldReport(Code(0xC0000005), true, true), "a crash with its crash file: the old report only");
            Check(!ExitCodes.ShouldReport(Code(0xC0000409), false, false), "SSBU_ARENA_EXIT_REPORT=0: nothing (as 0.2.78)");
            Check(!ExitCodes.ShouldReport(null, false, true), "exit code unknown: nothing");
            Check(!ExitCodes.Abnormal(Code(0xC000013A)), "Ctrl+C / shutdown / log-off (0xC000013A) is not a crash");
            Check(ExitCodes.Hex(Code(0xC0000409)) == "0xC0000409" && ExitCodes.Hex(3) == "3", "exit code text");
            Check(ExitCodes.Name(Code(0xC0000409)) == "STATUS_STACK_BUFFER_OVERRUN" && ExitCodes.Name(Code(0xC0000374)) == "STATUS_HEAP_CORRUPTION", "NTSTATUS names");
            Check(ExitCodes.Describe(Code(0xC0000409)).StartsWith("0xC0000409 STATUS_STACK_BUFFER_OVERRUN (a fast-fail"), "description: " + ExitCodes.Describe(Code(0xC0000409)));
            Check(ExitCodes.Describe(Code(0xC0001234)) == "0xC0001234", "an unknown NTSTATUS: its number only");
            Check(ExitCodes.Describe(3) == "3 (abort() in the C runtime)", "abort description");
        }
    }
}
