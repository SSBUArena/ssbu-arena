// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/exit-report-0279) the game's exit code, read by the launcher when the game ends (Core.Launch's cmd.exe passes it on).
// A game that dies without its own crash handler (a fast-fail, a heap corruption, a stack overflow, the C runtime's abort(), a
// driver that ends the process) leaves no work\*_crash.txt: CrashReport.SendExitReport then sends the exit code and the end of
// game.log. Only codes no normal end gives count: the NTSTATUS error / warning range (0x80000000 and up: what Windows sets
// when a process dies of an exception) and 3 (abort()). 0 (a normal quit) and the game's own small exit codes after a message
// it wrote itself (1, 2, 5, ...) never do; nor 0xC000013A (Ctrl+C, the PC shutting down or the user logging off).
// Tests: tools/launcher/arena_tests.
using System.Collections.Generic;

namespace Arena
{
    public static class ExitCodes
    {
        static readonly Dictionary<uint, string> Names = new Dictionary<uint, string>
        {
            { 0xC0000005, "STATUS_ACCESS_VIOLATION" },
            { 0xC0000006, "STATUS_IN_PAGE_ERROR" },
            { 0xC0000008, "STATUS_INVALID_HANDLE" },
            { 0xC0000017, "STATUS_NO_MEMORY" },
            { 0xC000001D, "STATUS_ILLEGAL_INSTRUCTION" },
            { 0xC0000025, "STATUS_NONCONTINUABLE_EXCEPTION" },
            { 0xC0000026, "STATUS_INVALID_DISPOSITION" },
            { 0xC000008C, "STATUS_ARRAY_BOUNDS_EXCEEDED" },
            { 0xC000008E, "STATUS_FLOAT_DIVIDE_BY_ZERO" },
            { 0xC0000094, "STATUS_INTEGER_DIVIDE_BY_ZERO" },
            { 0xC0000096, "STATUS_PRIVILEGED_INSTRUCTION" },
            { 0xC000009A, "STATUS_INSUFFICIENT_RESOURCES" },
            { 0xC00000FD, "STATUS_STACK_OVERFLOW" },
            { 0xC000012D, "STATUS_COMMITMENT_LIMIT" },
            { 0xC0000135, "STATUS_DLL_NOT_FOUND" },
            { 0xC0000139, "STATUS_ENTRYPOINT_NOT_FOUND" },
            { 0xC0000142, "STATUS_DLL_INIT_FAILED" },
            { 0xC000007B, "STATUS_INVALID_IMAGE_FORMAT" },
            { 0xC0000194, "STATUS_POSSIBLE_DEADLOCK" },
            { 0xC0000374, "STATUS_HEAP_CORRUPTION" },
            { 0xC0000409, "STATUS_STACK_BUFFER_OVERRUN" },
            { 0xC0000417, "STATUS_INVALID_CRUNTIME_PARAMETER" },
            { 0xC0000420, "STATUS_ASSERTION_FAILURE" },
            { 0xC000041D, "STATUS_FATAL_USER_CALLBACK_EXCEPTION" },
            { 0xC0000602, "STATUS_FAIL_FAST_EXCEPTION" },
            { 0xC0E90002, "STATUS_SYSTEM_INTEGRITY_POLICY_VIOLATION" },
            { 0xC000013A, "STATUS_CONTROL_C_EXIT" },
            { 0x80000003, "STATUS_BREAKPOINT" },
            { 0x80000004, "STATUS_SINGLE_STEP" },
            { 0xE06D7363, "a C++ exception nobody caught" },
        };

        static readonly Dictionary<uint, string> Meaning = new Dictionary<uint, string>
        {
            { 0xC0000409, "a fast-fail (__fastfail, a /GS check, an invalid parameter or abort in the C runtime)" },
            { 0xC0000374, "heap corruption" },
            { 0xC00000FD, "stack overflow" },
            { 0xC0000005, "an access violation the crash handler could not report" },
            { 0xC0000602, "a fast-fail" },
            { 0xC0E90002, "Smart App Control / App Control blocked a file of the game" },
            { 3, "abort() in the C runtime" },
        };

        /// <summary>"0xC0000409"; small codes in decimal</summary>
        public static string Hex(int code) => (uint)code >= 0x10000 ? "0x" + ((uint)code).ToString("X8") : code.ToString();

        /// <summary>"STATUS_STACK_BUFFER_OVERRUN", "abort()" for 3, or null</summary>
        public static string Name(int code) => code == 3 ? "abort()" : Names.TryGetValue((uint)code, out var n) ? n : null;

        /// <summary>"0xC0000409 STATUS_STACK_BUFFER_OVERRUN (a fast-fail ...)"</summary>
        public static string Describe(int code)
        {
            string n = Name(code), m = Meaning.TryGetValue((uint)code, out var x) ? x : null;
            return Hex(code) + (n != null && code != 3 ? " " + n : "") + (m != null ? " (" + m + ")" : "");
        }

        /// <summary>an end no normal quit gives (see the file's comment)</summary>
        public static bool Abnormal(int code) => code == 3 || ((uint)code >= 0x80000000 && (uint)code != 0xC000013A);

        /// <summary>the launcher sends an exit report: the switch on (CrashReport.ExitReportOn), the exit code known and abnormal, and
        /// no crash file written by the game in this run (that one is sent as before)</summary>
        public static bool ShouldReport(int? code, bool crashFileWritten, bool on) => on && code.HasValue && !crashFileWritten && Abnormal(code.Value);
    }
}
