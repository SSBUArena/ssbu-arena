// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/ticket-fields-0282) lobby tickets with more fields than "<uid>|<name>|<expiry>|<issued>": public.lobby_ticket adds
// "|d=<Discord id>" for an account linked to Discord (since 18/11), and 0.2.81 refused those from OpenSmash's pipe ("The online
// pass was refused", exit 56 no_pass). TicketInfo (OsProtocol.cs) and the hand-over (Handoff.cs, linked here with the stubs of
// TestStubs.cs) on made-up tickets: the signature is 64 hex characters of nothing, the ids are made up.
using System;
using System.Linq;
using Arena;

namespace Arena.Tests
{
    static partial class Program
    {
        static void TicketTests()
        {
            long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            const string uid = "0b6f1c3e-1111-2222-3333-444455556666", discord = "d=123456789012345678";
            string mac = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
            string T(params object[] f) => string.Join("|", f.Select(x => Convert.ToString(x, System.Globalization.CultureInfo.InvariantCulture))) + "." + mac;

            // TicketInfo.Parse / Usable
            string five = T(uid, "Player", now + 8 * 3600, now - 60, discord);
            var ti = TicketInfo.Parse(five, out string why);
            Check(ti != null && ti.Uid == uid && ti.Name == "Player" && ti.Expiry == now + 8 * 3600 && ti.Issued == now - 60, "0282: a 5-field ticket (|d=<Discord id>) is read: " + why);
            Check(ti != null && ti.Usable(now) && ti.Usable(now, 60) && ti.FreshForNewGame(now), "0282: a 5-field ticket is usable and fresh");
            Check(!TicketInfo.Parse(T(uid, "Player", now + 60, now - 7000, discord), out _).Usable(now), "0282: 5 fields about to expire: not usable");
            Check(!TicketInfo.Parse(T(uid, "Player", now + 8 * 3600, now + 3600, discord), out _).Usable(now), "0282: 5 fields issued in the future: not usable");
            Check(!TicketInfo.Parse(T(uid, "Player", now + 8 * 3600, now - 3 * 3600, discord), out _).FreshForNewGame(now), "0282: 5 fields issued 3 h ago: too old for a new game");
            var six = TicketInfo.Parse(T(uid, "Player", now + 3600, now, discord, "k=v"), out why);
            Check(six != null && six.Issued == now, "0282: a further key=value field (future extras) is skipped: " + why);
            var noIat = TicketInfo.Parse(T(uid, "Player", now + 3600, discord), out why);
            Check(noIat != null && noIat.Issued == 0 && noIat.Usable(now), "0282: key=value in place of the issue time: no issue time (as rb_lobby): " + why);
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600), out _) != null && TicketInfo.Parse(T(uid, "Player", now + 3600, now), out _) != null, "0282: 3 and 4 fields still read");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, "abc"), out _) == null, "0282: a 4th field that is neither a number nor key=value: refused");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, "junk"), out _) == null, "0282: an extra field that is not key=value: refused");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, ""), out _) == null, "0282: an empty extra field: refused");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, "d=1 2"), out _) == null, "0282: a space in an extra field: refused");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, "a=1", "b=2", "c=3", "d=4"), out _) != null, "0282: 8 fields: read");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, "a=1", "b=2", "c=3", "d=4", "e=5"), out why) == null && why == "not a lobby ticket", "0282: 9 fields: refused");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, "d=" + new string('1', 500)), out why) == null && why == "too long", "0282: over 512 characters: refused");
            Check(TicketInfo.Parse(T(uid, "Player", now + 3600, now, discord).Replace("." + mac, ""), out _) == null, "0282: 5 fields without a signature: refused");

            // the renewal time (Core.TicketRenewAfter): half the life, the same with and without |d=
            var r5 = TicketInfo.RenewAfter(T(uid, "Player", now + 8 * 3600, now, discord), now);
            var r4 = TicketInfo.RenewAfter(T(uid, "Player", now + 8 * 3600, now), now);
            Check(r5 == r4 && Math.Abs(r5.TotalSeconds - 4 * 3600) < 1, "0282: renewal of a 5-field ticket at half its life: " + r5);
            Check(Math.Abs(TicketInfo.RenewAfter(T(uid, "Player", now + 8 * 3600, discord), now).TotalSeconds - 4 * 3600) < 1, "0282: renewal without an issue time: 8 h assumed");
            Check(TicketInfo.RenewAfter("not a ticket", now) == TimeSpan.FromMinutes(10), "0282: renewal of something else: 10 minutes");

            // the scrubber of logs and crash reports (CrashReport.Clean -> TicketInfo.Scrub)
            foreach (var t in new[] { five, T(uid, "Player", now + 3600, now), T(uid, "Player", now + 3600), T(uid, "Two Words", now + 3600, now, discord, "k=v") })
            {
                string s = TicketInfo.Scrub("before " + t + " after\nnext line " + t);
                Check(s == "before <pass> after\nnext line <pass>", "0282: the scrubber removes the whole ticket (" + t.Split('|').Length + " fields): " + s.Replace("\n", "\\n"));
            }
            Check(!TicketInfo.Scrub("ticket: " + five).Contains("123456789012345678") && !TicketInfo.Scrub(five).Contains(uid), "0282: nothing of the Discord id or the account id is left");

            // the hand-over (Handoff.cs): OpenSmash's pipe line with a 5-field ticket is taken whole, the renewal too
            Environment.SetEnvironmentVariable("SSBU_ARENA_HANDOFF", null);
            TestLog.Lines.Clear();
            Check(Handoff.Take(five, "pipe") && Handoff.Active, "0282: Handoff.Take keeps a 5-field ticket (0.2.81: not taken -> no_pass)");
            Check(Handoff.Current() == five && Handoff.Uid == uid && Handoff.Name == "Player" && Handoff.From == "pipe", "0282: the ticket is kept whole (nothing stripped: the HMAC covers |d=)");
            Check(TestLog.Lines.Any(l => l.StartsWith("hand-over: online pass from the pipe taken")), "0282: the log says taken");
            string renewed = T(uid, "Player", now + 9 * 3600, now, discord);
            Handoff.Command(PipeCommand.Parse("{\"cmd\":\"ticket\",\"t\":\"" + renewed + "\"}"));
            Check(Handoff.Current() == renewed && Handoff.NewerThan(five) == renewed && Handoff.NewerThan(renewed) == null, "0282: a renewed 5-field ticket through the pipe (JSON line) replaces it");
            Check(!Handoff.Take(T("0b6f1c3e-9999-2222-3333-444455556666", "Other", now + 10 * 3600, now, discord), "pipe") && Handoff.Current() == renewed, "0282: another player's ticket is not taken");
            Check(!Handoff.Take(T(uid, "Player", now + 10 * 3600, now, "junk"), "pipe") && Handoff.Current() == renewed, "0282: a malformed one is not taken");
            Check(!TestLog.Lines.Any(l => l.Contains(mac) || l.Contains("123456789012345678") || l.Contains(uid)), "0282: the hand-over log holds nothing of a ticket");
        }
    }
}
