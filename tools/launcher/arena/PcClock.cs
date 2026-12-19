// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.93) a PC whose date or time is wrong: the online pass (issued and checked in server time) looks expired or "issued in the
// future" to it, and HTTPS can fail its certificate check. A player got "online pass refused" until they turned Windows' automatic
// time back on (BUGFIX_ARENA_1812 #12). Nothing here changes a check: the launcher only learns how far this PC's clock is from the
// servers' (the Date header of the Arena server's and GitHub's answers, or a pass issued "in the future") and adds one sentence to
// the online-pass and connection messages when it is more than 5 minutes off.
// Tests: tools/launcher/arena_tests (PcClockTests.cs).
using System;
using System.Globalization;
using System.Net;

namespace Arena
{
    public static class PcClock
    {
        public const long Tolerance = 300;      // seconds: TicketInfo.Usable's own skew
        static readonly object gate = new object();
        static long? skew;                      // server time - this PC's time, seconds (null = not known)

        /// <summary>server time - this PC's time in seconds, when known</summary>
        public static long? Skew { get { lock (gate) return skew; } }

        internal static void Reset() { lock (gate) skew = null; }

        /// <summary>an HTTP answer's Date header (RFC 1123, whole seconds); anything else is ignored</summary>
        public static void NoteHttpDate(string date, DateTimeOffset? pcNow = null)
        {
            if (string.IsNullOrEmpty(date)) return;
            if (!DateTimeOffset.TryParseExact(date.Trim(), "r", CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out var server)) return;
            long s = server.ToUnixTimeSeconds() - (pcNow ?? DateTimeOffset.UtcNow).ToUnixTimeSeconds();
            lock (gate) skew = s;
        }

        /// <summary>a pass issued later than this PC's now (beyond the tolerance): the clock is at least that much behind</summary>
        public static void NoteTicket(TicketInfo t, long pcNow)
        {
            if (t == null || t.Issued == 0 || t.Issued - pcNow <= Tolerance) return;
            lock (gate) if (skew == null || skew < t.Issued - pcNow) skew = t.Issued - pcNow;
        }

        /// <summary>the sentence for the player when this PC's clock is more than 5 minutes off, else null</summary>
        public static string Hint()
        {
            long? s = Skew;
            if (s == null || Math.Abs(s.Value) <= Tolerance) return null;
            return "This PC's clock is " + Amount(Math.Abs(s.Value)) + (s.Value > 0 ? " behind" : " ahead") + ": the online pass looks expired or not yet valid to it. " +
                   "Turn on Windows Settings > Time & language > Date & time > \"Set time automatically\" (then \"Sync now\"), and try again.";
        }

        /// <summary>a connection that failed its certificate check (a wrong date is the usual reason on a player's PC), else null</summary>
        public static string TlsHint(WebException e)
        {
            if (e == null || (e.Status != WebExceptionStatus.TrustFailure && e.Status != WebExceptionStatus.SecureChannelFailure)) return null;
            return Hint() ?? "The secure connection was refused: if this PC's date or time is wrong, turn on Windows Settings > Time & language > " +
                             "Date & time > \"Set time automatically\", and try again.";
        }

        /// <summary>message + " " + the hint, once</summary>
        public static string With(string message)
        {
            string h = Hint();
            return h == null || (message ?? "").Contains("clock is") ? message : message + " " + h;
        }

        static string Amount(long secs)
        {
            if (secs >= 2 * 86400) return (secs / 86400) + " days";
            if (secs >= 2 * 3600) return (secs / 3600) + " hours";
            if (secs >= 3600) return "about an hour";
            return Math.Max(5, secs / 60) + " minutes";
        }
    }
}
