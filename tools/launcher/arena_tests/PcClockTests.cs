// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.93) tests of tools/launcher/arena/PcClock.cs: a wrong PC clock said in the online-pass messages (BUGFIX_ARENA_1812 #12)
using System;
using System.Net;

namespace Arena.Tests
{
    static partial class Program
    {
        static void PcClockTests()
        {
            PcClock.Reset();
            Check(PcClock.Hint() == null && PcClock.With("x") == "x", "clock unknown: no hint, message unchanged");
            var pc = new DateTimeOffset(2026, 12, 19, 12, 0, 0, TimeSpan.Zero);
            PcClock.NoteHttpDate("Sat, 19 Dec 2026 12:02:00 GMT", pc);
            Check(PcClock.Skew == 120 && PcClock.Hint() == null, "2 minutes off: within the tolerance, no hint");
            PcClock.NoteHttpDate("Sat, 19 Dec 2026 15:00:00 GMT", pc);
            Check(PcClock.Skew == 3 * 3600, "Date header read: 3 hours");
            string h = PcClock.Hint();
            Check(h != null && h.StartsWith("This PC's clock is 3 hours behind") && h.Contains("Set time automatically"), "behind: " + h);
            PcClock.NoteHttpDate("Fri, 18 Dec 2026 12:00:00 GMT", pc);
            Check((PcClock.Hint() ?? "").StartsWith("This PC's clock is about") || (PcClock.Hint() ?? "").Contains("ahead"), "ahead: " + PcClock.Hint());
            Check(PcClock.Hint().Contains("24 hours ahead"), "a day ahead said in hours: " + PcClock.Hint());
            PcClock.NoteHttpDate("not a date", pc);
            PcClock.NoteHttpDate(null, pc);
            Check(PcClock.Skew == -86400, "junk Date headers ignored");
            string m = PcClock.With("Could not get your online pass: x.");
            Check(m.StartsWith("Could not get your online pass: x. This PC's clock is") && PcClock.With(m) == m, "With: added once");
            Check(PcClock.TlsHint(new WebException("t", WebExceptionStatus.TrustFailure)) == PcClock.Hint(), "certificate refused: the clock hint");
            Check(PcClock.TlsHint(new WebException("t", WebExceptionStatus.NameResolutionFailure)) == null, "no DNS: no clock hint");
            PcClock.Reset();
            Check((PcClock.TlsHint(new WebException("t", WebExceptionStatus.TrustFailure)) ?? "").StartsWith("The secure connection was refused"), "certificate refused, clock unknown: the general hint");
            // a pass issued 2 hours "in the future" (the PC is behind): not taken, and the clock is now known to be off
            long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            string mac = new string('a', 64);
            string future = "0c1d2e3f-1111-2222-3333-444455556666|Clock|" + (now + 10 * 3600) + "|" + (now + 2 * 3600) + "." + mac;
            Check(!Handoff.Take(future, "pipe"), "a pass issued in the future is not taken (as before)");
            Check(PcClock.Skew >= 2 * 3600 - 5 && (PcClock.Hint() ?? "").Contains("behind"), "...and the clock is known to be behind: " + PcClock.Hint());
            var ti = TicketInfo.Parse("0c1d2e3f-1111-2222-3333-444455556666|Clock|" + (now + 8 * 3600) + "|" + (now + 60) + "." + mac, out _);
            PcClock.Reset();
            PcClock.NoteTicket(ti, now);
            Check(PcClock.Skew == null, "a pass issued 1 minute ahead: within the tolerance, nothing learnt");
            PcClock.Reset();
        }
    }
}
