// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.95) the language the game shows. The one chosen in the game's own menu (F1: graphics.ini language) wins; without it
// (auto) an Arena installed or started from OpenSmash Ultimate takes the one chosen there (its config\display.ini, language);
// without that either the game asks Windows, as before. OpenSmash has nothing to pass: its file is read at every start, and
// the game writes a language it is given by hand into a save that holds another one (runtime/nnfs.c sysave_settle).
// The Arena menu's texts are one language's file (tools/ui/prepare_menu_classic.py): Region says which one it must be.
// tools/arena_cli/language.py is the same for macOS and Linux. SSBU_ARENA_OS_LANGUAGE=0: OpenSmash's choice is not read.
using System;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;

namespace Arena
{
    public static class GameLanguage
    {
        /// <summary>the languages of the game, as both games' settings files name them (OpenSmash: SettingDefaults.cs)</summary>
        static readonly string[] Codes = { "ja", "en-US", "en-GB", "fr", "fr-CA", "de", "it", "es", "es-419", "zh-Hans", "zh-Hant", "ko", "nl", "ru" };
        /// <summary>the languages by the number the save holds (runtime/nnmisc.c nnmisc_save_language), 0 to 10</summary>
        static readonly string[] BySave = { "ja", "en", "fr", "es", "de", "it", "nl", "ru", "zh", "zh", "ko" };
        const int SaveAt = 0x3C6098;

        /// <summary>a language as a settings file has it: its code, or null for auto, nothing or a word that is none</summary>
        public static string Known(string v)
        {
            v = Regex.Replace(v ?? "", @"\s*[;#].*$", "").Trim();
            return Codes.FirstOrDefault(c => c.Equals(v, StringComparison.OrdinalIgnoreCase));
        }

        /// <summary>the game language chosen in this OpenSmash Ultimate folder, or null (auto, no such folder or file, switched off)</summary>
        public static string OfOpenSmash(string folder)
        {
            if (string.IsNullOrEmpty(folder) || Environment.GetEnvironmentVariable("SSBU_ARENA_OS_LANGUAGE") == "0") return null;
            try
            {
                string f = Path.Combine(folder, "config", "display.ini");
                if (!File.Exists(f)) f = Path.Combine(folder, "display.ini");      // (before OpenSmash's config folder)
                if (!File.Exists(f)) return null;
                foreach (var l in SharedFile.ReadAllLines(f))
                {
                    var m = Regex.Match(l, @"^\s*language\s*=(.*)$", RegexOptions.IgnoreCase);
                    if (m.Success) return Known(m.Groups[1].Value);                // the first one, as OpenSmash reads it
                }
            }
            catch { }
            return null;
        }

        /// <summary>the language number in the save, -1 = no save (or one of another layout)</summary>
        public static int InSave(string saves)
        {
            try
            {
                if (!BaseSave.Made(saves)) return -1;
                using (var f = new FileStream(BaseSave.SaveFile(saves), FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    f.Position = SaveAt;
                    int b = f.ReadByte();
                    return b >= 0 && b < BySave.Length ? b : -1;
                }
            }
            catch { return -1; }
        }

        /// <summary>the message file (prepare_menu_classic.py REGIONS) of the language the game shows: the one chosen, else the one the
        /// save was made with (the game keeps it), else Windows' (its display language's name)</summary>
        public static int Region(string chosen, int inSave, string windows)
        {
            string c = chosen ?? windows ?? "";
            if (chosen == null && inSave >= 0 && !Primary(c).Equals(BySave[inSave])) c = BySave[inSave];
            switch (Primary(c))
            {
                case "fr": return Is(c, "fr-CA") ? 3 : 6;
                case "es": return Is(c, "es") || Is(c, "es-ES") ? 7 : 4;
                case "de": return 8;
                case "nl": return 9;
                case "it": return 10;
                case "ru": return 11;
                case "en": return Is(c, "en") || Is(c, "en-US") || Is(c, "en-CA") ? 2 : 5;
                default: return 2;      // Japanese, Korean and Chinese too: the open fonts lack their characters (nnmisc.c desired_language)
            }
        }
        static string Primary(string c) => c.Split('-')[0].ToLowerInvariant();
        static bool Is(string a, string b) => a.Equals(b, StringComparison.OrdinalIgnoreCase);
    }
}
