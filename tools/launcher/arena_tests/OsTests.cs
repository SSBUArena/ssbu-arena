// SPDX-License-Identifier: GPL-3.0-or-later
// (os-light) tests of tools/launcher/arena/OsProtocol.cs: the hand-off's arguments, exit codes, JSON lines, progress and its
// estimate, the disk rule and the lobby ticket's shape (made-up tickets only: no real signature)
using System;
using System.Collections.Generic;
using System.Linq;
using System.Web.Script.Serialization;

namespace Arena.Tests
{
    static partial class Program
    {
        static void OsTests()
        {
            // arguments
            var a = OsArgs.Parse(new[] { "--updated" });
            Check(a.Mode == OsMode.None && a.Error == null, "the launcher's own arguments: not a hand-off");
            a = OsArgs.Parse(new[] { "--setup-from-opensmash", @"D:\Games\OpenSmash Ultimate", "--no-ui", "--status-file", @"C:\t\s.json", "--jobs", "6" });
            Check(a.Mode == OsMode.Setup && a.Error == null && a.OpenSmash == @"D:\Games\OpenSmash Ultimate" && a.NoUi && a.StatusFile == @"C:\t\s.json" && a.Jobs == 6, "setup arguments");
            Check(a.Cleanup == "A" && a.Priority == "low" && !a.DryRun, "setup defaults: cleanup A, low priority");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--quiet" }).NoUi, "--quiet = --no-ui");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash" }).Error != null, "setup without a folder: error");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "--no-ui" }).Error != null, "setup with a flag in place of the folder: error");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "--no-ui" }).NoUi, "--no-ui holds also when the arguments are wrong (no message box)");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--jobs", "0" }).Error != null, "--jobs 0: error");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--cleanup", "B" }).Error != null, "--cleanup B: error (only A or none)");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--cleanup", "none" }).Cleanup == "none", "--cleanup none");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--priority", "idle" }).Priority == "idle", "--priority idle");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--frobnicate" }).Error != null, "an unknown option: error");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", @"D:\Open", "Smash" }).Error != null, "a path with spaces not in quotes: error");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--play-ranked" }).Error != null, "two commands at once: error");
            a = OsArgs.Parse(new[] { "--play-ranked", "--ticket-stdin" });
            Check(a.Mode == OsMode.PlayRanked && a.TicketStdin && a.Error == null, "play-ranked with the pipe");
            Check(OsArgs.Parse(new[] { "--play-ranked", "--jobs", "4" }).Error != null, "--jobs without setup: error");
            Check(OsArgs.Parse(new[] { "--updated", "--play-ranked" }).Error == null, "play-ranked after the launcher's self-update (--updated)");
            Check(OsArgs.Parse(new[] { "--setup-from-opensmash", "X", "--updated" }).Error != null, "--updated is not a setup option");
            Check(OsArgs.Parse(new[] { "--os-status", "--ticket-stdin" }).Error != null, "--ticket-stdin without play-ranked: error");
            Check(OsArgs.Parse(new[] { "--os-status" }).Mode == OsMode.Status, "status");
            a = OsArgs.Parse(new[] { "--setup-from-opensmash", @"D:\O S", "--install-dir", @"E:\A", "--no-ui", "--cleanup", "none" });
            var again = OsArgs.Parse(a.ToArgs().ToArray());
            Check(again.Error == null && again.OpenSmash == a.OpenSmash && again.InstallDir == a.InstallDir && again.NoUi && again.Cleanup == "none", "arguments survive ToArgs (the copy in the install folder)");

            // exit codes: unique numbers and names
            var codes = OsProtocol.AllCodes.ToList();
            Check(codes.Select(c => (int)c).Distinct().Count() == codes.Count && codes.Select(OsProtocol.Name).Distinct().Count() == codes.Count, "exit codes and names are unique");
            Check(Enum.GetValues(typeof(OsCode)).Cast<OsCode>().All(c => OsProtocol.Name(c) != "internal_error" || c == OsCode.Internal), "every exit code has its own name");
            Check(OsProtocol.Name(OsCode.DiskSpace) == "disk_space" && (int)OsCode.DiskSpace == 13, "disk_space = 13");
            Check(OsProtocol.InstallError("compile", "x") == OsCode.BuildFailed, "a build step failing: build_failed");
            Check(OsProtocol.InstallError("precheck", "this PC cannot run the installer: Disk: 4.0 GB free on C:\\, 8 GB needed") == OsCode.DiskSpace, "the PC check's disk: disk_space");
            Check(OsProtocol.InstallError("inputs", "no game files") == OsCode.InstallFailed, "another install step: install_failed");
            Check(OsProtocol.PhaseOf("compile") == "build" && OsProtocol.PhaseOf("menu") == "finish" && OsProtocol.PhaseOf("tools") == "install", "phases of install.py's steps");

            // JSON lines: one line, ASCII only, parseable, keys in order
            var e = OsProtocol.Error(OsCode.GameFilesInvalid, "Nicol\u00f2's \"data\"\nline 2", "need_gb", 13.0, "free_gb", 2.25);
            string j = OsProtocol.Json(e);
            Check(!j.Contains("\n") && j.All(ch => ch >= 0x20 && ch <= 0x7e), "JSON line: one line, ASCII only");
            var back = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(j);
            Check((int)back["v"] == 1 && (string)back["ev"] == "error" && (bool)back["ok"] == false && (int)back["code"] == 11 && (string)back["error"] == "game_files_invalid", "error line fields");
            Check((string)back["msg"] == "Nicol\u00f2's \"data\"\nline 2", "error text survives (non-ASCII as \\u)");
            Check(j.StartsWith("{\"v\":1,\"ev\":\"error\",\"ok\":false,\"code\":11"), "keys in order: " + j.Substring(0, Math.Min(60, j.Length)));
            Check(OsProtocol.Json(OsProtocol.Event("progress", "percent", 12.3456, "eta_s", null)) == "{\"v\":1,\"ev\":\"progress\",\"percent\":12.346,\"eta_s\":null}", "numbers and null");

            // progress: weighted by install.py's expectations, the estimate from the pace
            var p = new OsProgress();
            p.Plan(new[] { Tuple.Create("precheck", "Check this PC", 10.0), Tuple.Create("lift", "Translate", 30.0), Tuple.Create("compile", "Compile", 900.0), Tuple.Create("menu", "Menu", 60.0) });
            Check(p.Percent == OsProgress.InstallFrom, "nothing done: the start of install.py's share");
            p.Step("precheck", "start", 0, 0); p.Step("precheck", "done", 10, 10);
            p.Step("lift", "start", 0, 10); p.Step("lift", "done", 60, 70);        // twice as slow as expected
            double before = p.Percent;
            p.Step("compile", "start", 0, 70);
            p.Progress("compile", 450, 900, true, 100);
            Check(p.Percent > before && p.Current == "compile" && p.Title == "Compile", "a step's own progress moves the percentage");
            double? eta = p.EtaSeconds(100);
            Check(eta.HasValue && eta > 900, "estimate follows the pace (lift took twice its time): " + eta);
            p.Progress("compile", 500, 1000, false, 200);       // real counts: half done after 130 s of compile
            eta = p.EtaSeconds(200);
            Check(eta.HasValue && eta >= 130 + 60 && eta < 130 + 60 * 4 + 1, "a real count: the step's own pace: " + eta);
            p.Step("compile", "done", 300, 370); p.Step("menu", "skip", 0, 371);
            Check(Math.Abs(p.Percent - OsProgress.InstallTo) < 0.01, "every step done or skipped: the end of install.py's share");
            var r2 = new OsProgress();
            r2.Plan(new[] { Tuple.Create("dump", "Prepare the game files", 600.0), Tuple.Create("compile", "Compile", 900.0) });
            r2.Step("dump", "start", 0, 0);
            double p0 = r2.Percent;
            r2.Step("dump", "skip", 0, 1);
            Check(r2.Percent >= p0 && r2.Percent < OsProgress.InstallFrom + 1, "a skipped step takes no share of the bar (and the bar does not go back)");
            var q = new OsProgress();
            q.Plan(new[] { Tuple.Create("compile", "Compile", 900.0) });
            q.Step("compile", "start", 0, 0);
            Check(q.EtaSeconds(5) == null, "the first seconds: no estimate");

            // disk
            Check(OsDisk.NeedGb(false, false) == 9 && OsDisk.NeedGb(true, false) == 3 && OsDisk.NeedGb(true, true) == 6, "disk: fresh 9 GB (measured peak 5.9), update 3 GB, update after cleanup A 6 GB");
            Check(OsDisk.NeedGb(false, false, "0.5") == 0.5 && OsDisk.NeedGb(false, false, "x") == 9, "disk override (tests)");

            // lobby tickets (made up: the signature is 64 hex characters of nothing)
            long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            string sig = new string('a', 64);
            string T(string uid, string name, long exp, long iat) => uid + "|" + name + "|" + exp + (iat != 0 ? "|" + iat : "") + "." + sig;
            var ti = TicketInfo.Parse(T("0b6f1c3e-1111-2222-3333-444455556666", "Player", now + 8 * 3600, now - 60), out string why);
            Check(ti != null && ti.Name == "Player" && ti.Usable(now) && ti.FreshForNewGame(now), "a fresh ticket: " + why);
            Check(TicketInfo.Parse(T("0b6f1c3e-1111-2222-3333-444455556666", "Player", now + 8 * 3600, 0), out _) != null, "a ticket without its issue time (older format)");
            Check(!TicketInfo.Parse(T("0b6f1c3e-1111-2222-3333-444455556666", "Player", now + 60, now - 7000), out _).Usable(now), "about to expire: not usable");
            Check(!TicketInfo.Parse(T("0b6f1c3e-1111-2222-3333-444455556666", "Player", now + 8 * 3600, now - 3 * 3600), out _).FreshForNewGame(now), "issued 3 h ago: too old for a new game");
            Check(!TicketInfo.Parse(T("0b6f1c3e-1111-2222-3333-444455556666", "Player", now + 8 * 3600, now + 3600), out _).Usable(now), "issued in the future: not usable");
            Check(TicketInfo.Parse("eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.abc", out _) == null, "a JWT (an access token) is refused");
            Check(TicketInfo.Parse("id|name|123", out _) == null, "no signature: refused");
            Check(TicketInfo.Parse(T("0b6f1c3e-1111-2222-3333-444455556666", "Pla\u0001yer", now + 3600, now), out _) == null, "a control character in the name: refused");
            Check(TicketInfo.Parse(T("x;rm", "Player", now + 3600, now), out _) == null, "a strange user id: refused");
        }
    }
}
