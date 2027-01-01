// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's reading and writing of the game's ini files (moved out of Core.cs so that tools/launcher/arena_tests can try it).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;

namespace Arena
{
    public static partial class Core
    {
        public static readonly string[] StickAxes = { "LX", "LY", "RX", "RY" };

        /// <summary>a key that is on / off in controllers.ini (the key in any case, as the game takes it)</summary>
        internal static bool IniOn(Dictionary<string, string> ini, string key, bool def)
        {
            if (!ini.TryGetValue(key, out var v)) return def;
            v = v.Trim().ToLowerInvariant(); return v == "on" || v == "1" || v == "true" || v == "yes";
        }

        /// <summary>[general] invert.LX / LY / RX / RY as read. (31/12) Until 0.2.96 they were looked for as "invert.RY" among keys read in
        /// small letters: never found, so the launcher showed them off, could not turn them off, and wrote all four off with the next
        /// change of any other controller setting. ReadIniSection's answer takes a key in any case now</summary>
        internal static bool[] InvertOf(Dictionary<string, string> general) => StickAxes.Select(a => IniOn(general, "invert." + a, false)).ToArray();
        internal static Dictionary<string, string> InvertLines(bool[] on) => StickAxes.Select((a, i) => (a, i)).ToDictionary(x => "invert." + x.a, x => on[x.i] ? "on" : "off");

        internal static Dictionary<string, string> ReadIniSection(string path, string section)
        {
            var h = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (!File.Exists(path)) return h;
            bool on = false;
            foreach (var l in SharedFile.ReadAllLines(path))      // (0.2.93) shared, a few tries: 7820747b
            {
                var s = Regex.Match(l, @"^\s*\[(.+?)\]\s*$");
                if (s.Success) { on = string.Equals(s.Groups[1].Value.Trim(), section, StringComparison.OrdinalIgnoreCase); continue; }
                if (!on || Regex.IsMatch(l, @"^\s*[#;]")) continue;
                var m = Regex.Match(l, @"^\s*([A-Za-z0-9_.]+)\s*=\s*(.*?)\s*$");
                if (m.Success) h[m.Groups[1].Value.ToLowerInvariant()] = m.Groups[2].Value;
            }
            return h;
        }

        static string Get(Dictionary<string, string> h, string k) { return h.TryGetValue(k, out var v) && v != "" ? v : null; }

        public static Dictionary<string, string> ReadIni(string path)
        {
            var h = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (!File.Exists(path)) return h;
            foreach (var l in SharedFile.ReadAllLines(path))
            {
                if (Regex.IsMatch(l, @"^\s*[#;]")) continue;
                var m = Regex.Match(l, @"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*?)\s*$");
                if (m.Success) h[m.Groups[1].Value.ToLowerInvariant()] = m.Groups[2].Value;
            }
            return h;
        }

        // ini files of the game: change some keys, keep everything else (comments, other sections) as it is
        internal static void SetIniValues(string path, string section, Dictionary<string, string> vals)
        {
            var lines = File.Exists(path) ? SharedFile.ReadAllLines(path) : new string[0];
            var outl = new List<string>();
            var left = vals.ToDictionary(kv => kv.Key.ToLowerInvariant(), kv => kv.Value);
            bool inTarget = section == null, seen = section == null;
            foreach (var l in lines)
            {
                var h = Regex.Match(l, @"^\s*\[(.+?)\]\s*$");
                if (section != null && h.Success)
                {
                    if (inTarget) { foreach (var kv in left) outl.Add(kv.Key + " = " + kv.Value); left.Clear(); }
                    inTarget = string.Equals(h.Groups[1].Value.Trim(), section, StringComparison.OrdinalIgnoreCase);
                    if (inTarget) seen = true;
                }
                else if (inTarget && !Regex.IsMatch(l, @"^\s*[#;]"))
                {
                    var k = Regex.Match(l, @"^\s*([A-Za-z0-9_.]+)\s*=");
                    if (k.Success && left.ContainsKey(k.Groups[1].Value.ToLowerInvariant()))
                    {
                        string key = k.Groups[1].Value.ToLowerInvariant();
                        outl.Add(k.Groups[1].Value + " = " + left[key]); left.Remove(key); continue;
                    }
                }
                outl.Add(l);
            }
            if (left.Count > 0)
            {
                if (!seen) { outl.Add(""); outl.Add("[" + section + "]"); }
                foreach (var kv in left) outl.Add(kv.Key + " = " + kv.Value);
            }
            SharedFile.WriteAllLines(path, outl, SharedFile.Ini);
        }
    }
}
