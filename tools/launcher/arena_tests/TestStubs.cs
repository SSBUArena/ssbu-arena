// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/ticket-fields-0282) what Handoff.cs needs of the launcher, without its window: the log (kept in memory for the tests) and
// OsStd.Input (never set here: TicketTests does not read standard input).
using System.Collections.Generic;
using System.IO;

namespace Arena
{
    static class Updater
    {
        public static void Log(string s) { lock (Tests.TestLog.Lines) Tests.TestLog.Lines.Add(s); }
    }

    static class OsStd
    {
        public static Stream Input = null;
    }

    // (fix/0290-install) PythonSetup.cs's child processes (the launcher's is in SetupErrors.cs)
    static class ProcessEnv
    {
        public static void Set(System.Diagnostics.ProcessStartInfo psi, string name, string value) => psi.EnvironmentVariables[name] = value;
    }
}

namespace Arena.Tests
{
    static class TestLog
    {
        public static readonly List<string> Lines = new List<string>();
    }
}
