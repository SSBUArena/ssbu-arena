// SPDX-License-Identifier: GPL-3.0-or-later
// DLC added to OpenSmash Ultimate after Arena's setup: the add-on contents in OpenSmash's dump\modules\aoc.cfg are read again at
// every start of the game and the missing ones are added to build\config\dlc.txt (runtime/nnmisc.c aoc_load). Until now only the
// setup read them (scripts/install.py shared_dlc_rows, the same lines and the same sum). Only ids are read, entries are only added.
// "Clear DLC" in the launcher leaves dlc_off.txt beside the list: then nothing is added until a DLC folder is chosen again.
// SSBU_SHARED_DLC=0: off.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;

namespace Arena
{
    static class SharedDlc
    {
        const long First = 0x01006A800016E000L + 0x1000;

        public static string OffMark(string dlcFile) => Path.Combine(Path.GetDirectoryName(dlcFile), "dlc_off.txt");

        /// <summary>an index as the runtime reads it (aoc_parse): decimal, 0x..., or the whole 16-digit id; 0 = none</summary>
        static int Index(string line)
        {
            var m = Regex.Match(line, @"^[ \t]*(?:0[xX]([0-9a-fA-F]+)|([0-9a-fA-F]{16})|([0-9]+))[ \t]*(?:#.*)?$");
            if (!m.Success) return 0;
            bool hex = !m.Groups[3].Success;
            string d = m.Groups[1].Success ? m.Groups[1].Value : hex ? m.Groups[2].Value : m.Groups[3].Value;
            if (!long.TryParse(d, hex ? NumberStyles.AllowHexSpecifier : NumberStyles.None, CultureInfo.InvariantCulture, out long v)) return 0;
            if (v > 0xfff) v -= First;
            return v > 0 && v < 0x1000 ? (int)v : 0;
        }

        /// <summary>adds what OpenSmash's list has and dlc.txt has not; returns how many were added (0 = the file was not touched)</summary>
        public static int Add(string dlcFile, string aocCfg)
        {
            if (File.Exists(OffMark(dlcFile)) || !File.Exists(aocCfg)) return 0;
            var there = new SortedSet<int>();
            foreach (var l in File.ReadAllLines(aocCfg))
            {
                var m = Regex.Match(l, @"^\s*[0-9]+\s+([0-9A-Fa-f]{16})\b");
                if (!m.Success) continue;
                long i = (long)ulong.Parse(m.Groups[1].Value, NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture) - First;
                if (i > 0 && i < 0x1000) there.Add((int)i);
            }
            var lines = File.Exists(dlcFile) ? File.ReadAllLines(dlcFile).ToList() : new List<string>();
            there.ExceptWith(lines.Select(l => Index(Regex.Replace(l, @"^[ \t]*#off ", ""))));      // "#off 0x005": turned off by the player in the game's F1 menu (runtime/menu.cpp dlc_save), so it stays off
            if (there.Count == 0) return 0;
            if (lines.Count == 0) lines.Add("# add-on contents owned (index = add-on content id - application id - 0x1000)");
            foreach (int i in there) lines.Add(string.Format("0x{0:x3}   # from OpenSmash Ultimate ({1:X16})", i, First + i));
            Directory.CreateDirectory(Path.GetDirectoryName(dlcFile));
            SharedFile.WriteAllLines(dlcFile, lines.ToArray(), new UTF8Encoding(false));
            return there.Count;
        }

        /// <summary>before the game starts; an OpenSmash folder that is gone or cannot be read changes nothing and stops nothing</summary>
        public static void BeforePlay(string dlcFile, string openSmash, Action<string> log)
        {
            if (string.IsNullOrEmpty(openSmash) || Environment.GetEnvironmentVariable("SSBU_SHARED_DLC") == "0") return;
            try
            {
                int n = Add(dlcFile, Path.Combine(openSmash, @"dump\modules\aoc.cfg"));
                if (n > 0) log("PLAY: " + n + " add-on contents added from OpenSmash Ultimate's list");
            }
            catch (Exception e) { log("PLAY: OpenSmash Ultimate's add-on contents were not read: " + e.Message); }
        }
    }
}
