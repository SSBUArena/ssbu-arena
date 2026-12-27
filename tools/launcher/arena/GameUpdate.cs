// SPDX-License-Identifier: GPL-3.0-or-later
// The one game update SSBU Arena is made from: 13.0.5. An install made from 13.0.2 / 13.0.4 still starts, and is asked for the
// files of 13.0.5 (MainWindow.OldGame, UpdateWindow, OsSetup); scripts/game_move.py builds the new game beside the old one.
// SSBU_ARENA_OLD_GAMES=1: the older updates are taken as before.
using System;
using System.IO;
using System.Text.RegularExpressions;

namespace Arena
{
    public static class GameUpdate
    {
        public const string Wanted = "13.0.5";
        /// <summary>what a player looks for: the file's own version number</summary>
        public const string FileHint = "a .nsp or .nsz file, its name usually has [v2031616]";

        public static bool Refused(string version) =>
            (version == "13.0.2" || version == "13.0.4") && Environment.GetEnvironmentVariable("SSBU_ARENA_OLD_GAMES") != "1";

        /// <summary>the version of the game a build folder's state.json names, null = none</summary>
        public static string FromState(string stateJson)
        {
            var m = Regex.Match(stateJson ?? "", "\"game_version\"\\s*:\\s*\"(\\d+\\.\\d+\\.\\d+)\"");
            return m.Success ? m.Groups[1].Value : null;
        }

        /// <summary>the game update an update file's name says ([v1966080], 13.0.4), null = the name does not say</summary>
        public static string FromFileName(string path)
        {
            string n;
            try { n = Path.GetFileName(path ?? ""); } catch { return null; }
            var v = Regex.Match(n, @"\[v(\d+)\]", RegexOptions.IgnoreCase);
            if (v.Success && long.TryParse(v.Groups[1].Value, out long num) && num % 65536 == 0 && num / 65536 >= 28 && num / 65536 <= 31) return "13.0." + (num / 65536 - 26);
            var m = Regex.Match(n, @"(?<![\d.])(13\.0\.\d)(?!\d|\.\d)");
            return m.Success ? m.Groups[1].Value : null;
        }

        /// <summary>why an update file cannot be used, from its name; null = nothing against it</summary>
        public static string FileProblem(string path)
        {
            string v = FromFileName(path);
            return v == null || v == Wanted || !Refused(v) && v != "13.0.3" ? null
                : "This is update " + v + ": SSBU Arena needs the game's last update, " + Wanted + " (its name usually has [v2031616]).";
        }

        public const string Title = "The game's update 13.0.5 is needed";

        public static string Text(string version, bool openSmash) =>
            "Your SSBU Arena was made from the game's update " + version + ". From this version on it runs only the last one, " + Wanted + ".\n\n" +
            (openSmash ? "OpenSmash Ultimate is on this PC and has it: start from its game files (nothing to look for, no second copy), or choose your own files: "
                       : "Choose your own files: ") +
            "your game, its update " + Wanted + " (" + FileHint + ") and your prod.keys.\n\n" +
            "The game you have now stays until the new one is ready, and still starts for local play. Your saves, settings and replays stay.";

        /// <summary>the same in one line, for OpenSmash's launcher and the log</summary>
        public static string Short(string version) => "the game here is update " + version + ", SSBU Arena needs " + Wanted;
    }
}
