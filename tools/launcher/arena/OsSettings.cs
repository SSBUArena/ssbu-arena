// SPDX-License-Identifier: GPL-3.0-or-later
// (os-protocol-v2) --settings-get and --settings-set: the settings of OsSettingsSchema.cs bound to Core's fields, read and written
// with the same code as Arena's window. --settings-set does what the window does for the same change: Core.Load, the fields changed
// as MainWindow.ReadFields / PadGeneral_Changed / DeadZone_Changed change them, then Core.Save (the window saves when it closes or
// at PLAY) and, for the controllers' [general] keys, Core.SavePadGeneral / SaveDeadZone (the window writes those at once). So the
// files get the same bytes, and graphics.ini keeps the choices of the game's own menu (F1): Save writes only the keys that changed
// since the file was read (Core.gfxSeen). config\account.txt is never written here (Core.NoAccountFile).
// While SSBU Arena's window is open (the launcher, or a page opened with --opensmash) --settings-set answers busy: the window
// keeps the settings in memory and would write its own at its close. While the game of this install runs, the settings it reads
// only at its start are refused (game_running); the controllers' keys apply at once (the game reads controllers.ini again).
// Also OsLocks: who holds SSBU Arena's named mutexes (the window, --play, a setup, a page), for these commands and --os-status.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace Arena
{
    /// <summary>(os-protocol-v2) SSBU Arena's named mutexes, looked at without taking them (Mutex.TryOpenExisting: a mutex exists
    /// while a process holds it open)</summary>
    static class OsLocks
    {
        public const string Launcher = @"Local\SSBUArena.Launcher";      // the window (App.OnlyLauncher), --play, a setup for a moment
        public const string Play = @"Local\SSBUArena.Play";              // --play, for its whole run
        public const string Setup = @"Local\SSBUArena.OsSetup";          // --setup-from-opensmash, --action that runs the setup
        public const string Page = @"Local\SSBUArena.Page";              // --page ... --opensmash

        public static bool Exists(string name)
        {
            try { if (Mutex.TryOpenExisting(name, out var m)) { m.Dispose(); return true; } }
            catch (UnauthorizedAccessException) { return true; }
            return false;
        }

        /// <summary>SSBU Arena's own window: the launcher (its mutex without a --play behind it) or a page opened by OpenSmash</summary>
        public static bool WindowOpen() => (Exists(Launcher) && !Exists(Play) && !Exists(Setup)) || Exists(Page);

        /// <summary>(fix/0281) the text of 3 busy (OsRules.BusyText)</summary>
        public static string BusyText(bool play, bool setup, bool page) => OsRules.BusyText(play, setup, page);
    }

    static class OsSettings
    {
        static string Bool(bool b) => b ? "true" : "false";
        static readonly string[] WinModes = { "windowed", "borderless", "fullscreen" }, Bgs = { "original", "black", "custom" },
                                 Loads = { "auto", "start", "loading" }, Waits = { "auto", "hold", "skip" }, Kbs = { "auto", "1", "2", "none" };
        static readonly string[] Inverts = { "invert_lx", "invert_ly", "invert_rx", "invert_ry" };
        static int Pct(double v) => (int)Math.Round(v * 100);
        static string At(string[] a, int i) => a[Math.Max(0, Math.Min(a.Length - 1, i))];

        /// <summary>a hash of the three settings files: changes when any setting changes (OpenSmash reads again then)</summary>
        public static string Rev()
        {
            using (var h = SHA256.Create())
            {
                foreach (var n in new[] { "launcher.ini", "graphics.ini", "controllers.ini" })
                {
                    string p = Path.Combine(Core.Cfg, n);
                    byte[] b = File.Exists(p) ? File.ReadAllBytes(p) : new byte[0];
                    h.TransformBlock(b, 0, b.Length, null, 0);
                    h.TransformBlock(new byte[] { 0 }, 0, 1, null, 0);
                }
                h.TransformFinalBlock(new byte[0], 0, 0);
                return string.Concat(h.Hash.Take(8).Select(x => x.ToString("x2")));
            }
        }

        /// <summary>why the server region cannot be chosen here (as the window's box is disabled), or null</summary>
        static string RegionLock()
        {
            if (Regions.Override != null) return "a server set by hand (online_server in launcher.ini, or SSBU_ONLINE_SERVER)";
            if (Environment.GetEnvironmentVariable("SSBU_ONLINE_REGION") is string v && v.Trim() != "") return "SSBU_ONLINE_REGION";
            return null;
        }

        /// <summary>the setting's value now, as the schema's canonical string (null: none)</summary>
        public static string Value(string id)
        {
            switch (id)
            {
                case "input_delay": return "auto";      // (0.2.89) Auto is the only input delay
                case "region": return Regions.Id(Regions.Setting);
                case "ping": return Bool(Core.Ping);
                case "max_ping": return Core.MaxPing > 0 ? Core.MaxPing.ToString(CultureInfo.InvariantCulture) : "off";
                case "rooms_relay": return Bool(Core.RoomsRelay);
                case "crash_reports": return Bool(Core.CrashReports);
                case "record_ranked": return Bool(Core.RecMatchmaking);
                case "record_rooms": return Bool(Core.RecLdn);
                case "record_arena": return Bool(Core.RecArena);
                case "record_local": return Bool(Core.RecLocal);
                case "window": return At(WinModes, Core.WindowMode);
                case "window_size": return Core.WindowSize.Replace(" ", "");
                case "aspect": return Core.Aspect == 1 ? "stretch" : "keep";
                case "resolution_scale": return Bench.CurrentResolutionScale().ToString("0.##", CultureInfo.InvariantCulture);
                case "stage_bg": return At(Bgs, Core.StageBg);
                case "shader_load": return At(Loads, Core.ShaderLoad);
                case "shader_wait": return At(Waits, Core.ShaderWait);
                case "fps": return Bool(Core.Fps);
                case "volume": return Core.Volume.ToString(CultureInfo.InvariantCulture);
                case "keyboard": return At(Kbs, Core.Keyboard);
                case "deadzone": return Pct(Core.DeadZone).ToString(CultureInfo.InvariantCulture);
                case "outer_zone": return Pct(Core.OuterZone).ToString(CultureInfo.InvariantCulture);
                case "trigger_threshold": return Pct(Core.TriggerThreshold).ToString(CultureInfo.InvariantCulture);
                case "rumble": return Bool(Core.Rumble);
                case "rumble_strength": return Pct(Core.RumbleStrength).ToString(CultureInfo.InvariantCulture);
                case "gc_switch": return Bool(Core.GcSwitch);
                case "complete_save": return Bool(Core.CompleteSave);
                case "saves_folder": return Core.Saves;
            }
            int inv = Array.IndexOf(Inverts, id);
            return inv >= 0 ? Bool(Core.Invert[inv]) : null;
        }

        /// <summary>the value in Core's field as the window's controls set it. pad: SavePadGeneral needed; dz: SaveDeadZone needed</summary>
        static void Apply(string id, string v, ref bool pad, ref bool dz, ref double? scale)
        {
            bool on = v == "true";
            int n = 0;
            int.TryParse(v, NumberStyles.Integer, CultureInfo.InvariantCulture, out n);
            switch (id)
            {
                case "input_delay": return;      // (0.2.89) Auto only: nothing to keep ("auto" is the only choice)
                case "region": Regions.Setting = Regions.ById(v); return;      // ("auto": -1)
                case "ping": Core.Ping = on; return;
                case "max_ping": Core.MaxPing = v == "off" ? 0 : int.Parse(v, CultureInfo.InvariantCulture); return;
                case "rooms_relay": Core.RoomsRelay = on; Core.DirectTold = true; return;      // graphics.ini rooms_direct; the game reads it at its start
                case "crash_reports": Core.CrashReports = on; return;
                case "record_ranked": Core.RecMatchmaking = on; return;
                case "record_rooms": Core.RecLdn = on; return;
                case "record_arena": Core.RecArena = on; return;
                case "record_local": Core.RecLocal = on; return;
                case "window": Core.WindowMode = Array.IndexOf(WinModes, v); return;
                case "window_size": if (v != Value("window_size")) Core.WindowSize = v; return;      // (ReadFields: a size set in the game stays until changed)
                case "aspect": Core.Aspect = v == "stretch" ? 1 : 0; return;
                case "resolution_scale": scale = BenchFallback.ParseScale(v); return;
                case "stage_bg": Core.StageBg = Array.IndexOf(Bgs, v); return;
                case "shader_load": Core.ShaderLoad = Array.IndexOf(Loads, v); return;
                case "shader_wait": Core.ShaderWait = Array.IndexOf(Waits, v); return;
                case "fps": Core.Fps = on; return;
                case "volume": if (n != Core.Volume) Core.Volume = n; return;
                case "keyboard": Core.Keyboard = Array.IndexOf(Kbs, v); return;
                case "deadzone": Core.DeadZone = n / 100.0; dz = true; return;
                case "outer_zone": Core.OuterZone = n / 100.0; pad = true; return;
                case "trigger_threshold": Core.TriggerThreshold = n / 100.0; pad = true; return;
                case "rumble": Core.Rumble = on; pad = true; return;
                case "rumble_strength": Core.RumbleStrength = n / 100.0; pad = true; return;
                case "gc_switch": Core.GcSwitch = on; return;      // launcher.ini; the game reads SSBU_GC_SWITCH at its start
                case "complete_save": if (on != Core.CompleteSave) Core.CompleteSaveChosen = true; Core.CompleteSave = on; return;      // (0.2.47) a choice: kept
            }
            int inv = Array.IndexOf(Inverts, id);
            if (inv >= 0) { Core.Invert[inv] = on; pad = true; }
        }

        static object Typed(SettingDef d, string v)
        {
            if (v == null) return null;
            if (d.Type == "bool") return v == "true";
            if (d.Type == "slider") return int.Parse(v, CultureInfo.InvariantCulture);
            return v;
        }

        static Dictionary<string, object> Item(SettingDef d)
        {
            var it = new Dictionary<string, object> { { "id", d.Id }, { "label", d.Label }, { "type", d.Type } };
            if (d.Type != "action" && d.Type != "page") it["value"] = Typed(d, Value(d.Id));
            if (d.Type == "choice")
            {
                var ch = d.Choices.Select(c => (object)new object[] { c[0], c[1] }).ToList();
                string cur = Value(d.Id);
                if (d.Id == "window_size" && !d.Choices.Any(c => c[0] == cur)) ch.Add(new object[] { cur, cur + " (set in the game)" });
                if (d.Id == "resolution_scale" && !d.Choices.Any(c => c[0] == cur)) ch.Add(new object[] { cur, cur + "x (set in the game)" });
                it["choices"] = ch;
            }
            if (d.Type == "slider") { it["min"] = d.Min; it["max"] = d.Max; it["step"] = d.Step; it["unit"] = d.Unit; }
            if (d.Action != null) it["action"] = d.Action;
            if (d.Page != null) it["page"] = d.Page;
            it["help"] = d.Help;
            it["applies"] = d.Applies;
            it["shared_with_opensmash"] = d.Shared;
            if (d.Id == "region" && RegionLock() is string why) it["locked"] = why;
            if (d.Id == "rooms_relay") it["asked"] = Core.DirectTold;      // false: say it before the first online start, then --settings-set the answer
            return it;
        }

        static bool Installed(OsOut o)
        {
            if (Core.Repo != null && File.Exists(Core.Exe)) return true;
            o.Emit(OsProtocol.Error2(OsCode.NotInstalled, "SSBU Arena is not installed beside this SSBU-Arena.exe (or its game is not built yet)"));
            return false;
        }

        /// <summary>--settings-get: one line, the schema with the values</summary>
        public static int Get(OsOut o)
        {
            if (!Installed(o)) return (int)OsCode.NotInstalled;
            Core.Load(false);
            var groups = new List<object>();
            foreach (var g in OsSettingsSchema.Groups)
            {
                var items = OsSettingsSchema.All.Where(d => d.Group == g[0]).Select(d => (object)Item(d)).ToList();
                if (items.Count > 0) groups.Add(new Dictionary<string, object> { { "id", g[0] }, { "title", g[1] }, { "items", items } });
            }
            o.Emit(OsProtocol.Event2("settings", "ok", true, "version", Updater.Current.ToString(3), "install_dir", Core.Repo, "rev", Rev(),
                                     "game_running", OsSetup.GameRunningHere(Core.Work), "launcher_open", OsLocks.WindowOpen(), "groups", groups));
            return 0;
        }

        /// <summary>--settings-set: a JSON object {"id": value, ...} on standard input; one line with what was applied and refused</summary>
        public static int Set(OsOut o, string input)
        {
            if (!Installed(o)) return (int)OsCode.NotInstalled;
            Dictionary<string, object> req;
            try { req = new JavaScriptSerializer { MaxJsonLength = 1 << 20 }.Deserialize<Dictionary<string, object>>(input ?? ""); }
            catch (Exception e) { o.Emit(OsProtocol.Error2(OsCode.BadArguments, "standard input is not a JSON object {\"id\": value}: " + e.GetBaseException().Message)); return (int)OsCode.BadArguments; }
            if (req == null) { o.Emit(OsProtocol.Error2(OsCode.BadArguments, "standard input is empty: a JSON object {\"id\": value} is expected")); return (int)OsCode.BadArguments; }
            if (OsLocks.WindowOpen())
            {
                o.Emit(OsProtocol.Error2(OsCode.Busy, "SSBU Arena's window is open (its launcher or one of its pages): it would write its own settings when it closes. Close it, then try again."));
                return (int)OsCode.Busy;
            }
            Core.Load(false);
            bool running = OsSetup.GameRunningHere(Core.Work);
            var applied = new List<string>();
            var changed = new List<string>();
            var rejected = new List<object>();
            bool pad = false, dz = false, nextStart = false, live = false;
            double? newScale = null;
            foreach (var kv in req)
            {
                var d = OsSettingsSchema.Find(kv.Key);
                string v = OsSettingsSchema.Normalize(d, kv.Value, out string why);
                if (v != null && d.Id == "region" && RegionLock() != null) { v = null; why = "locked"; }
                if (v != null && running && d.Applies == "next_start") { v = null; why = "game_running"; }
                if (v == null) { rejected.Add(new Dictionary<string, object> { { "id", kv.Key }, { "why", why } }); continue; }
                applied.Add(d.Id);
                if (Value(d.Id) == v && !(d.Id == "rooms_relay" && !Core.DirectTold)) continue;      // (the first answer is written also when it changes nothing)
                Apply(d.Id, v, ref pad, ref dz, ref newScale);
                changed.Add(d.Id);
                if (d.Applies == "live") live = true; else nextStart = true;
            }
            var follow = new List<string>();
            if (changed.Count > 0)
            {
                try
                {
                    Core.NoAccountFile = true;
                    if (dz) Core.SaveDeadZone();
                    if (pad) Core.SavePadGeneral();
                    if (newScale.HasValue) Core.ApplyBenchSettings(newScale, blackStageBg: false);
                    Core.Save();
                }
                catch (Exception e)
                {
                    o.Emit(OsProtocol.Error2(OsCode.Internal, "the settings could not be written: " + e.GetBaseException().Message));
                    return (int)OsCode.Internal;
                }
                Updater.Log("settings-set (OpenSmash): " + string.Join(", ", changed.Select(id => id + " = " + Value(id))));
                if (changed.Contains("stage_bg") && Core.StageBg > 0 && !Core.StagesReady()) follow.Add("make-stages");
            }
            o.Emit(OsProtocol.Event2("settings", "ok", true, "applied", applied, "changed", changed, "rejected", rejected,
                                     "applies", nextStart ? "next_start" : live ? "live" : null, "follow_up", follow, "rev", Rev()));
            return 0;
        }
    }
}
