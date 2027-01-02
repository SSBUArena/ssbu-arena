// SPDX-License-Identifier: GPL-3.0-or-later
// (os-protocol-v2) The schema of the settings OpenSmash Ultimate's launcher shows in its "SSBU Arena" section (--settings-get) and
// changes (--settings-set): one list of every setting, with its group, type, values, labels, help, when it takes effect and the
// OpenSmash setting it is the same as. Nothing here reads or writes a file (OsSettings.cs binds the ids to Core's fields), so
// tools/launcher/arena_tests checks the list and the validation without an install. A new setting here shows up in OpenSmash
// without a release of OpenSmash: it draws the rows from this list.
//   type     bool | choice | slider (min, max, step, unit) | path (read only, "Open") | action (runs --action) | page (opens --page)
//   applies  next_start: read by the game when it starts (refused while the game of this install runs)
//            live: the game reads it again within a second (controllers.ini)
//   shared_with_opensmash  region | ping | crash_reports: the same setting in both games (the user's decision of 03/12: only these
//            three are one row in OpenSmash; window, size and volume stay separate, each game's F1 menu writes its own file)
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;

namespace Arena
{
    public sealed class SettingDef
    {
        public string Id, Group, Type, Label, Help, Applies, Shared, Action, Page, Unit;
        public string[][] Choices;          // [value, label]
        public int Min, Max, Step = 1;
    }

    public static class OsSettingsSchema
    {
        public static readonly string[][] Groups = {
            new[] { "online", "Online" }, new[] { "replays", "Replays" }, new[] { "video", "Video" }, new[] { "audio", "Audio" },
            new[] { "controllers", "Controllers" }, new[] { "saves", "Saves" }, new[] { "files", "Game files" }, new[] { "more", "More" } };

        static string[][] C(params string[] vl) { var r = new List<string[]>(); for (int i = 0; i + 1 < vl.Length; i += 2) r.Add(new[] { vl[i], vl[i + 1] }); return r.ToArray(); }

        static SettingDef B(string g, string id, string label, string help, string applies = "next_start", string shared = null) =>
            new SettingDef { Group = g, Id = id, Type = "bool", Label = label, Help = help, Applies = applies, Shared = shared };
        static SettingDef Ch(string g, string id, string label, string help, string[][] choices, string applies = "next_start", string shared = null) =>
            new SettingDef { Group = g, Id = id, Type = "choice", Label = label, Help = help, Choices = choices, Applies = applies, Shared = shared };
        static SettingDef Sl(string g, string id, string label, string help, int min, int max, int step, string unit, string applies) =>
            new SettingDef { Group = g, Id = id, Type = "slider", Label = label, Help = help, Min = min, Max = max, Step = step, Unit = unit, Applies = applies };
        static SettingDef Act(string g, string id, string label, string help, string action) =>
            new SettingDef { Group = g, Id = id, Type = "action", Label = label, Help = help, Action = action };
        static SettingDef Pg(string g, string id, string label, string help, string page) =>
            new SettingDef { Group = g, Id = id, Type = "page", Label = label, Help = help, Page = page };

        public static readonly string[] WindowSizes = { "1280x720", "1600x900", "1920x1080", "2560x1440" };

        public static readonly List<SettingDef> All = new List<SettingDef>
        {
            Ch("online", "input_delay", "Input delay",
               "Auto is the only input delay: chosen from your ping at the start of each online match and agreed with the other player, so that both use the same delay.",
               C("auto", "Auto (from the ping, the same for both players)")),      // (0.2.89) Auto only (the fixed 1..7 frames are gone, as in OpenSmash 0.6.0); kept as a row so that OpenSmash sees "auto"
            Ch("online", "region", "Server region",
               "Auto measures the ping to each server and uses the closest. Players on different servers do not see each other.",
               C("auto", "Auto (closest server)", "eu", "Europe", "na-east", "NA East", "sa", "South America"), shared: "region"),
            B("online", "ping", "Show ping on screen", "Each player's own ping to the server, next to that player: yours next to you, your opponent's next to your opponent. Connected directly: half of the way between you. Green up to 30 ms, yellow up to 60, red above.", shared: "ping"),
            Ch("online", "max_ping", "Max ping",
               "Only opponents whose own ping is up to this. After 5 minutes it opens to everyone.",
               C("off", "Off", "25", "25 ms", "50", "50 ms", "75", "75 ms", "100", "100 ms", "125", "125 ms", "150", "150 ms", "175", "175 ms", "200", "200 ms")),
            B("online", "rooms_relay", "Always use the relay",
              "Rooms with friends and strangers connect the players directly when they can, which lowers the delay; the other player's PC then knows your internet address (IP). On: everything goes through the Arena server and nobody receives your address. One of the two players is enough. Online Ranked always goes through the server."),
            B("online", "crash_reports", "Send crash reports",
              "When the game crashes, its log goes to the Arena server to help fix it: your account, game version, graphics card and Windows version.", "live", "crash_reports"),

            B("replays", "record_ranked", "Record Online Ranked", "Ranked matches (the server finds you an opponent), and matches by code."),
            B("replays", "record_rooms", "Record online rooms", "Rooms with other players, played over the Arena server."),
            B("replays", "record_arena", "Record Battle Arena", "Not available yet: the choice is kept for when it comes."),
            B("replays", "record_local", "Record local matches", "Smash on this PC (against friends or CPUs). They stay on this PC."),

            Ch("video", "window", "Window", "How the game's window looks.", C("windowed", "Windowed", "borderless", "Borderless", "fullscreen", "Fullscreen")),
            Ch("video", "window_size", "Window size", "Windowed mode only.", WindowSizes.Select(w => new[] { w, w }).ToArray()),
            Ch("video", "aspect", "Aspect", null, C("keep", "16:9 (black bars)", "stretch", "Stretched (fill)")),
            Ch("video", "resolution_scale", "Resolution scale",
               "Internal render resolution. Lowering it (0.5x or 0.25x) helps weaker graphics cards hold 60 fps.",
               C("0.25", "0.25x", "0.5", "0.5x", "0.75", "0.75x", "1", "1x (default)", "1.5", "1.5x", "2", "2x")),
            Ch("video", "stage_bg", "Stage background",
               "On the six competitive stages. Only you see it. Black and custom need the backgrounds made from your game files once (about 240 MB): --action make-stages.",
               C("original", "Original", "black", "Black (no background)", "custom", "Custom (your files)")),
            Ch("video", "shader_load", "Shader loading",
               "For each match: only the shaders of the match's fighters and stage are loaded, as it loads (about 3 GB less RAM). Automatic: for each match on a PC with 16 GB of RAM or less.",
               C("auto", "Automatic (from your RAM)", "start", "All at the start (more RAM)", "loading", "For each match (less RAM)")),
            Ch("video", "shader_wait", "Shader wait",
               "When an effect's shader is not ready yet. Auto: on AMD cards the effect is left out for a few frames instead of freezing the game. Hold: always wait for it. Skip: never wait.",
               C("auto", "Auto (default)", "hold", "Hold", "skip", "Skip")),
            B("video", "fps", "FPS counter", "A small counter at the top right of the game. Also in the game's menu."),

            Sl("audio", "volume", "Volume", "The game's volume when it starts; the menu in the game changes it while you play.", 0, 100, 1, "%", "next_start"),

            Ch("controllers", "keyboard", "Keyboard plays as", null, C("auto", "Automatic", "1", "Player 1", "2", "Player 2", "none", "None"), "live"),
            Sl("controllers", "deadzone", "Dead zone", "How far a stick moves before the game sees it. Raise it if your character moves by itself.", 0, 40, 1, "%", "live"),
            Sl("controllers", "outer_zone", "Outer zone", "How far a stick must go for a full tilt. Lower it if a worn stick never reaches a full tilt.", 60, 100, 1, "%", "live"),
            Sl("controllers", "trigger_threshold", "Triggers count from", "How far an analog trigger must be pressed to count. Lower it for a lighter shield press.", 5, 95, 1, "%", "live"),
            B("controllers", "rumble", "Vibration", "The controller vibrates when the game asks for it.", "live"),
            Sl("controllers", "rumble_strength", "Vibration strength", "100 % is as the game asks.", 0, 200, 5, "%", "live"),
            B("controllers", "invert_lx", "Invert left stick (horizontal)", null, "live"),
            B("controllers", "invert_ly", "Invert left stick (vertical)", null, "live"),
            B("controllers", "invert_rx", "Invert right stick (horizontal)", null, "live"),
            B("controllers", "invert_ry", "Invert right stick (vertical)", null, "live"),
            B("controllers", "gc_switch", "GameCube controller: 1:1 with the Switch",
              "Sticks and triggers play as on a Nintendo Switch (no dead zone). Off keeps Arena's own scaling. Only your own controller changes; your opponent needs nothing. Set the GameCube adapter's switch to Wii U: in PC mode this option does nothing."),
            Pg("controllers", "controls", "Controls and name tags", "Click an action, press a button; the keyboard's keys; name tags. Opens SSBU Arena's own page.", "settings:controls"),

            B("saves", "complete_save", "Everything already unlocked",
              "Challenges, music, Mii outfits and movies given and already shown, before the next start. A copy of the save is kept in save-backups."),
            new SettingDef { Group = "saves", Id = "saves_folder", Type = "path", Label = "Saves folder", Help = "SSBU Arena's saves and replays (separate from OpenSmash's)." },

            Act("files", "repair_files", "Check and repair", "Checks the game files against the list the setup made; missing or changed ones are made again.", "repair-files"),
            Act("files", "repair_code", "Rebuild the game code", "Builds the game DLL again from this version's sources (minutes).", "repair-code"),
            Act("files", "prepare_shaders", "Prepare the shaders now", "The shader preparation PLAY would make, now.", "prepare-shaders"),
            Act("files", "delete_shaders", "Delete the shaders", "The next PLAY prepares them again (about 10 minutes). For wrong pictures or stutters after a driver update.", "delete-shaders"),
            Act("files", "make_stages", "Make the stage backgrounds", "From your game files (about 240 MB), for the black and custom backgrounds.", "make-stages"),
            Act("files", "install_codecs", "Install the video codecs", "The Microsoft Store packages the opening movie needs.", "install-codecs"),

            Pg("more", "replays_page", "Replays", "Your recorded matches, the 3D viewer, make a replay public.", "replays"),
            Act("more", "benchmark", "Benchmark", "Test whether this PC holds 60 fps and automatically try lighter settings if needed.", "benchmark"),
            Pg("more", "bench_page", "Benchmark (Arena window)", "How fast this PC runs the game.", "settings:benchmark"),
            Pg("more", "help_page", "Help and logs", "Send the logs with a report code.", "settings:help"),
        };

        public static SettingDef Find(string id) => All.FirstOrDefault(d => d.Id == id);

        /// <summary>a requested value made the canonical string of its type: bool "true" / "false", a choice's value, a slider's integer
        /// on its step; null + why when it cannot be one</summary>
        public static string Normalize(SettingDef d, object raw, out string why)
        {
            why = null;
            if (d == null) { why = "unknown"; return null; }
            switch (d.Type)
            {
                case "bool":
                    if (raw is bool b) return b ? "true" : "false";
                    if (raw is int bi && (bi == 0 || bi == 1)) return bi == 1 ? "true" : "false";
                    if (raw is string bs)
                    {
                        string l = bs.Trim().ToLowerInvariant();
                        if (l == "true" || l == "on" || l == "1") return "true";
                        if (l == "false" || l == "off" || l == "0") return "false";
                    }
                    why = "not_a_bool"; return null;
                case "choice":
                    {
                        string s = raw is string cs ? cs.Trim()
                                 : raw is int ci ? ci.ToString(CultureInfo.InvariantCulture)
                                 : raw is long cl ? cl.ToString(CultureInfo.InvariantCulture)
                                 : raw is decimal cm ? cm.ToString("0.##", CultureInfo.InvariantCulture)
                                 : raw is double cd && !double.IsNaN(cd) && !double.IsInfinity(cd) ? cd.ToString("0.##", CultureInfo.InvariantCulture)
                                 : null;
                        if (s != null && d.Id == "resolution_scale" && double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out double rsv) && !double.IsNaN(rsv) && !double.IsInfinity(rsv))
                            s = rsv.ToString("0.##", CultureInfo.InvariantCulture);
                        var c = s == null ? null : d.Choices.FirstOrDefault(x => string.Equals(x[0], s, StringComparison.OrdinalIgnoreCase));
                        if (c == null) { why = "not_a_choice"; return null; }
                        return c[0];
                    }
                case "slider":
                    {
                        double v;
                        if (raw is int si) v = si;
                        else if (raw is long sl) v = sl;
                        else if (raw is double sd) v = sd;
                        else if (raw is decimal sm) v = (double)sm;
                        else if (!(raw is string ss && double.TryParse(ss.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out v))) { why = "not_a_number"; return null; }
                        if (double.IsNaN(v) || v < d.Min || v > d.Max) { why = "out_of_range"; return null; }
                        int step = Math.Max(1, d.Step);
                        int r = d.Min + (int)Math.Round((v - d.Min) / step, MidpointRounding.AwayFromZero) * step;
                        return Math.Max(d.Min, Math.Min(d.Max, r)).ToString(CultureInfo.InvariantCulture);
                    }
                default:
                    why = "read_only"; return null;
            }
        }
    }
}
