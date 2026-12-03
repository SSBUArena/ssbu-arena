// SPDX-License-Identifier: GPL-3.0-or-later
// (os-protocol-v2) tests of the v2 commands' pure parts: arguments, codes and their fixing action, the v2 lines, the pipe's
// commands (made-up tickets only) and the settings schema (OsSettingsSchema.cs)
using System;
using System.Collections.Generic;
using System.Linq;
using System.Web.Script.Serialization;

namespace Arena.Tests
{
    static partial class Program
    {
        static void OsV2Tests()
        {
            // arguments
            var a = OsArgs.Parse(new[] { "--play", "--ticket-stdin" });
            Check(a.Mode == OsMode.Play && a.TicketStdin && !a.Offline && a.Error == null, "v2: --play with the pipe");
            a = OsArgs.Parse(new[] { "--play", "--offline", "--allow-original-menu" });
            Check(a.Mode == OsMode.Play && a.Offline && a.AllowOriginalMenu && a.Error == null, "v2: --play --offline --allow-original-menu");
            Check(OsArgs.Parse(new[] { "--updated", "--play" }).Error == null, "v2: --play after a self-update");
            Check(OsArgs.Parse(new[] { "--settings-get" }).Mode == OsMode.SettingsGet && OsArgs.Parse(new[] { "--settings-set" }).Mode == OsMode.SettingsSet, "v2: settings get / set");
            a = OsArgs.Parse(new[] { "--action", "repair-files", "--full" });
            Check(a.Mode == OsMode.Action && a.ActionName == "repair-files" && a.Full && a.Error == null, "v2: --action repair-files --full");
            Check(OsArgs.Parse(new[] { "--action", "format-c" }).Error != null, "v2: an unknown action: error");
            Check(OsArgs.Parse(new[] { "--action" }).Error != null, "v2: --action without a name: error");
            a = OsArgs.Parse(new[] { "--uninstall", "--keep-saves", "--dry-run" });
            Check(a.Mode == OsMode.Uninstall && a.KeepSaves && a.DryRun && a.Error == null, "v2: --uninstall --keep-saves --dry-run");
            Check(OsArgs.Parse(new[] { "--play", "--settings-get" }).Error != null, "v2: two commands at once: error");
            Check(OsArgs.Parse(new[] { "--action", "make-stages", "--uninstall" }).Error != null, "v2: --action and --uninstall at once: error");
            Check(OsArgs.Parse(new[] { "--settings-get", "--offline" }).Error != null, "v2: --offline without --play: error");
            Check(OsArgs.Parse(new[] { "--play", "--keep-saves" }).Error != null, "v2: --keep-saves without --uninstall: error");
            Check(OsArgs.Parse(new[] { "--play", "--full" }).Error != null, "v2: --full without --action: error");
            Check(OsArgs.Parse(new[] { "--settings-set", "--ticket-stdin" }).Error != null, "v2: --ticket-stdin with settings: error");
            Check(OsArgs.Parse(new[] { "--page", "settings:controls", "--opensmash" }).Mode == OsMode.None, "v2: --page is the window's (not a command without a window)");

            // codes, actions, lines
            Check((int)OsCode.OnlineSettings == 50 && (int)OsCode.GameFiles == 51 && (int)OsCode.Codecs == 52 && (int)OsCode.ArenaMenu == 53 &&
                  (int)OsCode.GameCode == 54 && (int)OsCode.SharedData == 55 && (int)OsCode.NoPass == 56, "v2: codes 50-56");
            Check(OsProtocol.Name(OsCode.ArenaMenu) == "arena_menu" && OsProtocol.Name(OsCode.NoPass) == "no_pass", "v2: code names");
            Check(OsProtocol.ActionFor(OsCode.GameFiles) == "repair-files" && OsProtocol.ActionFor(OsCode.GameCode) == "repair-code" &&
                  OsProtocol.ActionFor(OsCode.Codecs) == "install-codecs" && OsProtocol.ActionFor(OsCode.OnlineSettings) == "settings" &&
                  OsProtocol.ActionFor(OsCode.Busy) == null, "v2: the action that fixes each code");
            Check(OsProtocol.ActionFor(OsCode.GameFiles) == null || OsProtocol.Actions.Contains(OsProtocol.ActionFor(OsCode.GameFiles)), "v2: a fixing action is an --action name");
            Check(OsProtocol.Protocol == 2 && OsProtocol.MinProtocol == 1 && OsProtocol.Commands.Contains("settings-set") && OsProtocol.Commands.Contains("page"), "v2: protocol 2, commands");
            var js = new JavaScriptSerializer();
            var e = js.Deserialize<Dictionary<string, object>>(OsProtocol.Json(OsProtocol.Error2(OsCode.GameCode, "x", "step", null)));
            Check((int)e["v"] == 2 && (string)e["ev"] == "error" && (int)e["code"] == 54 && (string)e["error"] == "game_code" && (string)e["action"] == "repair-code", "v2: error line with its action");
            e = js.Deserialize<Dictionary<string, object>>(OsProtocol.Json(OsProtocol.Event2("play", "state", "game_started", "pid", 5)));
            Check((int)e["v"] == 2 && (string)e["ev"] == "play" && (string)e["state"] == "game_started" && (int)e["pid"] == 5, "v2: event line");

            // the pipe (made-up tickets)
            var p = PipeCommand.Parse("u1|Name|1999999999|1700000000.abcdef");
            Check(p.Kind == "ticket" && p.Ticket.StartsWith("u1|"), "pipe: a plain line is a ticket (v1)");
            p = PipeCommand.Parse("{\"cmd\":\"ticket\",\"t\":\"u1|N|1|2.ff\"}");
            Check(p.Kind == "ticket" && p.Ticket == "u1|N|1|2.ff", "pipe: {cmd:ticket}");
            p = PipeCommand.Parse("{\"cmd\":\"mastery\",\"lines\":[\"mario 1200 3\",\"bad line\\u0007\",\"BAD 1\",\"luigi 5\"]}");
            Check(p.Kind == "mastery" && p.Lines.Count == 2 && p.Dropped == 2 && p.Lines[1] == "luigi 5", "pipe: mastery lines, the bad ones dropped");
            p = PipeCommand.Parse("{\"cmd\":\"avatar\",\"name\":\"icon_12\"}");
            Check(p.Kind == "avatar" && p.Avatar == "icon_12", "pipe: avatar");
            Check(PipeCommand.Parse("{\"cmd\":\"avatar\",\"name\":\"..\\\\x\"}").Kind == "bad", "pipe: avatar with a path: refused");
            Check(PipeCommand.Parse("{\"cmd\":\"launch_nukes\"}").Kind == "unknown", "pipe: an unknown command: ignored");
            Check(PipeCommand.Parse("{not json").Kind == "bad" && PipeCommand.Parse("").Kind == "bad", "pipe: bad lines");

            // the schema
            var all = OsSettingsSchema.All;
            Check(all.Select(d => d.Id).Distinct().Count() == all.Count, "schema: unique ids");
            Check(all.All(d => OsSettingsSchema.Groups.Any(g => g[0] == d.Group)), "schema: every row in a known group");
            Check(all.Where(d => d.Shared != null).Select(d => d.Id).OrderBy(x => x).SequenceEqual(new[] { "crash_reports", "ping", "region" }), "schema: shared with OpenSmash = region, ping, crash_reports only");
            Check(all.Where(d => d.Type == "action").All(d => OsProtocol.Actions.Contains(d.Action)), "schema: every action row runs a known --action");
            Check(all.Where(d => d.Type == "choice").All(d => d.Choices.Length > 1), "schema: choices have choices");
            Check(all.Where(d => d.Type == "slider").All(d => d.Min < d.Max && d.Step >= 1), "schema: sliders have a range");
            var dz = OsSettingsSchema.Find("deadzone");
            Check(OsSettingsSchema.Normalize(dz, 12, out _) == "12" && OsSettingsSchema.Normalize(dz, "12.6", out _) == "13", "normalize: slider (number, text)");
            Check(OsSettingsSchema.Normalize(dz, 41, out var why) == null && why == "out_of_range", "normalize: slider out of range");
            Check(OsSettingsSchema.Normalize(OsSettingsSchema.Find("rumble_strength"), 102, out _) == "100", "normalize: slider on its step (5)");
            Check(OsSettingsSchema.Normalize(OsSettingsSchema.Find("input_delay"), 3, out _) == "3" && OsSettingsSchema.Normalize(OsSettingsSchema.Find("input_delay"), "AUTO", out _) == "auto", "normalize: choice (number, case)");
            Check(OsSettingsSchema.Normalize(OsSettingsSchema.Find("input_delay"), "9", out why) == null && why == "not_a_choice", "normalize: not a choice");
            Check(OsSettingsSchema.Normalize(OsSettingsSchema.Find("ping"), true, out _) == "true" && OsSettingsSchema.Normalize(OsSettingsSchema.Find("ping"), "off", out _) == "false", "normalize: bool");
            Check(OsSettingsSchema.Normalize(OsSettingsSchema.Find("ping"), "maybe", out why) == null && why == "not_a_bool", "normalize: not a bool");
            Check(OsSettingsSchema.Normalize(OsSettingsSchema.Find("saves_folder"), "C:\\x", out why) == null && why == "read_only", "normalize: a path is read only");
            Check(OsSettingsSchema.Normalize(null, 1, out why) == null && why == "unknown", "normalize: an unknown id");

            // (fix/0281) what a run of install.py on an existing light install keeps (OsKeep: the window's repair, the game update, --action)
            Func<string, bool> isOs = d => d == @"D:\Games\OpenSmash";
            Check(OsKeep.Shared(null, true, true, @"D:\Games\OpenSmash", isOs) == @"D:\Games\OpenSmash", "keep: a light install's repair names its OpenSmash folder");
            Check(OsKeep.Shared(null, true, false, @"D:\Games\OpenSmash", isOs) == null, "keep: an install with its own game data: nothing named");
            Check(OsKeep.Shared(null, false, true, @"D:\Games\OpenSmash", isOs) == null, "keep: another install location: nothing named");
            Check(OsKeep.Shared(null, true, true, @"D:\Gone", isOs) == null && OsKeep.Shared(null, true, true, null, isOs) == null, "keep: the linked folder gone: install.py's own rule");
            Check(OsKeep.Shared("off", true, true, @"D:\Games\OpenSmash", isOs) == "off" && OsKeep.Shared("auto", true, true, @"D:\Games\OpenSmash", isOs) == "auto", "keep: the run's own choice wins (Settings > Game files: back to the own copy)");
            Check(OsKeep.NoShortcuts(true, true), "keep: no shortcuts on an install OpenSmash set up");
            Check(!OsKeep.NoShortcuts(true, false), "keep: an install of Arena's own window: shortcuts as in 0.2.80");
            Check(!OsKeep.NoShortcuts(false, true), "keep: another install location: shortcuts as in 0.2.80");
        }
    }
}
