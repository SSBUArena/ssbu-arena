// SPDX-License-Identifier: GPL-3.0-or-later
// (os-light) SSBU-Arena.exe --play-ranked: OpenSmash Ultimate's launcher hands over the player's online pass, never the account.
// Both launchers sign in to the same accounts (Supabase project ssbu-arena); a lobby ticket (public.lobby_ticket,
// "<user id>|<name>|<expiry>|<issued>.<HMAC>", a few hours) is what the game needs online, and all it can do is let that
// player's game into the lobby until it expires. So OpenSmash asks for a FRESH ticket for this start (the lobby takes one
// ticket per game, and a new game only with a ticket issued in the last 2 hours) and passes it:
//   - through a pipe (recommended): --ticket-stdin, the ticket as the first line of standard input, a renewed one as a further
//     line whenever OpenSmash renews it (the pipe stays open while the game runs, so the game stays online past the first
//     ticket's life);
//   - or in the environment variable SSBU_ARENA_HANDOFF_TICKET (one ticket, no renewal). It is taken out of this process's
//     environment at once, so the game and anything else started from here never inherit it.
// Never on the command line (other programs can read it) and never in a file. Nothing of a ticket is ever logged: only that
// one came, from where, and its expiry. Passwords and refresh tokens never cross: if SSBU Arena has its own session it is used
// as always (a ticket handed over is then ignored), and with neither, Arena's own sign-in shows.
// SSBU_ARENA_HANDOFF=0: no ticket is taken (Arena's own sign-in only).
// (os-protocol-v2) a pipe line starting with "{" is a JSON command (OsProtocol.cs PipeCommand): {"cmd":"ticket","t":...} as a bare
// line, {"cmd":"mastery","lines":[...]} and {"cmd":"avatar","name":...} kept here for --play (OsPlay.cs). Unknown ones are ignored.
using System;
using System.IO;
using System.Threading;

namespace Arena
{
    public static class Handoff
    {
        public const string EnvName = "SSBU_ARENA_HANDOFF_TICKET";
        public static bool On => Environment.GetEnvironmentVariable("SSBU_ARENA_HANDOFF") != "0";

        static readonly object gate = new object();
        static string ticket;
        static TicketInfo info;
        public static string From = "none";        // environment | pipe | none
        static readonly ManualResetEventSlim first = new ManualResetEventSlim(false);

        static long Now => DateTimeOffset.UtcNow.ToUnixTimeSeconds();

        /// <summary>a ticket handed over is there and usable now</summary>
        public static bool Active { get { lock (gate) return On && info != null && info.Usable(Now, 60); } }
        public static string Name { get { lock (gate) return info?.Name; } }
        public static string Uid { get { lock (gate) return info?.Uid; } }

        /// <summary>the ticket for the game (the newest handed over); throws when there is none usable</summary>
        public static string Current()
        {
            lock (gate)
            {
                if (!On || info == null) throw new Exception("No online pass was handed over by OpenSmash Ultimate: sign in to SSBU Arena.");
                if (!info.Usable(Now, 60)) throw new Exception(PcClock.With("The online pass handed over by OpenSmash Ultimate has expired: start Ranked from OpenSmash again, or sign in to SSBU Arena."));      // (0.2.93) + a wrong clock
                return ticket;
            }
        }

        /// <summary>a ticket offered (environment or pipe): kept when it has the shape of a lobby ticket, is usable and is not older
        /// than the one kept (same player only). Logs never hold it.</summary>
        public static bool Take(string t, string from)
        {
            if (!On) return false;
            var ti = TicketInfo.Parse(t, out string why);
            if (ti != null && !ti.Usable(Now)) { PcClock.NoteTicket(ti, Now); why = "expired or issued in the future" + (PcClock.Hint() != null ? "; this PC's clock is off by " + PcClock.Skew + " s" : ""); ti = null; }
            if (ti == null) { Updater.Log("hand-over: an online pass from the " + from + " was not taken (" + why + ")"); return false; }
            lock (gate)
            {
                if (info != null && info.Uid != ti.Uid) { Updater.Log("hand-over: an online pass of another player from the " + from + " was not taken"); return false; }
                if (info != null && ti.Expiry <= info.Expiry) return false;
                ticket = t.Trim(); info = ti; From = from;
            }
            Updater.Log("hand-over: online pass from the " + from + " taken (expires " + DateTimeOffset.FromUnixTimeSeconds(ti.Expiry).ToLocalTime().ToString("HH:mm") +
                        (ti.FreshForNewGame(Now) ? "" : "; issued over 2 hours ago: the lobby may refuse a new game with it") + ")");
            first.Set();
            return true;
        }

        /// <summary>SSBU_ARENA_HANDOFF_TICKET, then removed from this process's environment (the game must not inherit it)</summary>
        public static void FromEnvironment()
        {
            string t = Environment.GetEnvironmentVariable(EnvName);
            if (t == null) return;
            Environment.SetEnvironmentVariable(EnvName, null);
            Take(t, "environment");
        }

        /// <summary>--ticket-stdin: standard input read line by line in the background (each line a ticket); waits up to wait for
        /// the first one</summary>
        public static void FromStdin(TimeSpan wait)
        {
            var t = new Thread(() =>
            {
                try
                {
                    using (var r = new StreamReader(OsStd.Input ?? Console.OpenStandardInput()))      // (fix/0281: OsStd.KeepHere's private copy)
                    {
                        string line;
                        while ((line = r.ReadLine()) != null)
                            if (line.Trim().Length > 0) Command(PipeCommand.Parse(line));
                    }
                }
                catch (Exception e) { Updater.Log("hand-over: standard input could not be read (" + e.GetType().Name + ")"); }
            }) { IsBackground = true, Name = "handoff-stdin" };
            t.Start();
            first.Wait(wait);
        }

        /// <summary>(os-protocol-v2) the mastery lines and the avatar OpenSmash sent last (null: none), and how many commands came</summary>
        public static volatile System.Collections.Generic.List<string> MasteryLines;
        public static volatile string Avatar;
        static int commands;
        public static int Commands => Volatile.Read(ref commands);

        /// <summary>(os-protocol-v2) one line of the pipe: a ticket (bare or {"cmd":"ticket"}), mastery, avatar; anything else
        /// is only logged by its kind (never its text)</summary>
        public static void Command(PipeCommand c)
        {
            switch (c.Kind)
            {
                case "ticket": Take(c.Ticket, "pipe"); break;
                case "mastery":
                    MasteryLines = c.Lines;
                    Updater.Log("hand-over: mastery from the pipe, " + c.Lines.Count + " line(s)" + (c.Dropped > 0 ? ", " + c.Dropped + " refused (shape)" : ""));
                    break;
                case "avatar": Avatar = c.Avatar; Updater.Log("hand-over: avatar from the pipe: " + c.Avatar); break;
                default: Updater.Log("hand-over: a pipe line was ignored (" + c.Kind + ": " + c.Why + ")"); break;
            }
            Interlocked.Increment(ref commands);
        }

        /// <summary>a newer ticket than the one the game has (the renewal through the pipe), or null</summary>
        public static string NewerThan(string have)
        {
            var h = TicketInfo.Parse(have, out _);
            lock (gate)
            {
                if (info == null || !info.Usable(Now, 60)) return null;
                return h == null || info.Expiry > h.Expiry ? ticket : null;
            }
        }
    }
}
