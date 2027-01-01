// SPDX-License-Identifier: GPL-3.0-or-later
// tests of tools/launcher/arena/CoreIni.cs: the stick inversions of controllers.ini read back as they were written (31/12)
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace Arena.Tests
{
    static partial class Program
    {
        static void CoreIniTests()
        {
            foreach (string key in new[] { "invert.RY", "invert.ry", "Invert.Ry" })
            {
                string f = Path.Combine(Tmp, "invert.ini");
                File.WriteAllLines(f, new[] { "; kept", "[general]", "deadzone = 0.10", key + " = on", "[type xbox]", "invert.LX = on" });
                bool[] Read() => Core.InvertOf(Core.ReadIniSection(f, "general"));
                Check(Read().SequenceEqual(new[] { false, false, false, true }), key + " = on: read as on (and only that one)");
                // another controller setting is changed: SavePadGeneral writes the four as they are
                var inv = Read(); var d = Core.InvertLines(inv); d["rumble"] = "off"; Core.SetIniValues(f, "general", d);
                Check(Read()[3] && !Core.IniOn(Core.ReadIniSection(f, "general"), "rumble", true), key + ": still on after another setting changed");
                inv = Read(); inv[3] = false; Core.SetIniValues(f, "general", Core.InvertLines(inv));
                Check(!Read().Any(x => x), key + ": turned off again");
                inv = Read(); inv[0] = inv[2] = true; Core.SetIniValues(f, "general", Core.InvertLines(inv));
                Check(Read().SequenceEqual(new[] { true, false, true, false }), key + ": two others on");
                var all = File.ReadAllLines(f);
                Check(all.Count(x => x.ToLowerInvariant().StartsWith("invert.ry")) == 1 && all[0] == "; kept" && all.Contains("invert.LX = on") && all.Contains(key + " = off"), key + ": one line of it, written as it was, the rest untouched");
            }
            Check(!Core.InvertOf(new Dictionary<string, string>()).Any(x => x), "no line: off");
        }
    }
}
