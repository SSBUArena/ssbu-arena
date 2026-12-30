// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.95) tests of tools/launcher/arena/GameLanguage.cs: the language chosen in OpenSmash Ultimate, and the menu's message file.
// tests/arena_language_test.py has the same cases for tools/arena_cli/game_language.py.
using System;
using System.IO;

namespace Arena.Tests
{
    static partial class Program
    {
        static void GameLanguageTests()
        {
            string os = Path.Combine(Tmp, "os_lang"), cfg = Path.Combine(os, "config");
            Directory.CreateDirectory(cfg);
            Check(GameLanguage.OfOpenSmash(null) == null && GameLanguage.OfOpenSmash(os) == null, "language: no folder, no display.ini: none");
            string ini = Path.Combine(cfg, "display.ini");
            foreach (var t in new[] { new[] { "language = en-US", "en-US" }, new[] { "language=EN-gb   ; mine", "en-GB" }, new[] { "language = auto", null }, new[] { "language =", null },
                                      new[] { "language = klingon", null }, new[] { "ui_language = de", null }, new[] { "; language = de\nlanguage = it\nlanguage = fr", "it" } })
            {
                File.WriteAllText(ini, "; display.ini\n\nwindow = windowed\n" + t[0] + "\nvolume = 25\n");
                Check(GameLanguage.OfOpenSmash(os) == t[1], "language: display.ini \"" + t[0].Replace("\n", " / ") + "\": " + (t[1] ?? "none"));
            }
            File.WriteAllText(ini, "language = en-US\n");
            Environment.SetEnvironmentVariable("SSBU_ARENA_OS_LANGUAGE", "0");
            Check(GameLanguage.OfOpenSmash(os) == null, "language: SSBU_ARENA_OS_LANGUAGE=0: not read");
            Environment.SetEnvironmentVariable("SSBU_ARENA_OS_LANGUAGE", null);

            // chosen, in the save, Windows' -> message file
            foreach (var t in new[] { Tuple.Create("en-US", 5, "it-IT", 2), Tuple.Create("en-GB", -1, "it-IT", 5), Tuple.Create("ja", 1, "it-IT", 2), Tuple.Create("es-419", -1, "", 4), Tuple.Create("es", -1, "", 7),
                                      Tuple.Create((string)null, -1, "it-IT", 10), Tuple.Create((string)null, 1, "it-IT", 2), Tuple.Create((string)null, 5, "en-US", 10), Tuple.Create((string)null, 1, "en-GB", 5),
                                      Tuple.Create((string)null, 2, "fr-CA", 3), Tuple.Create((string)null, 2, "fr-FR", 6), Tuple.Create((string)null, -1, "es-MX", 4), Tuple.Create((string)null, -1, "pl-PL", 2) })
                Check(GameLanguage.Region(t.Item1, t.Item2, t.Item3) == t.Item4, "language: menu for chosen " + (t.Item1 ?? "none") + ", save " + t.Item2 + ", Windows " + t.Item3 + ": message file " + t.Item4);

            string saves = Path.Combine(Tmp, "lang_saves");
            Check(GameLanguage.InSave(saves) == -1, "language: no save: none");
            Directory.CreateDirectory(Path.GetDirectoryName(BaseSave.SaveFile(saves)));
            var d = new byte[BaseSave.Size];
            BitConverter.GetBytes(BaseSave.Size).CopyTo(d, 0); BitConverter.GetBytes(BaseSave.Format).CopyTo(d, 4);
            d[0x3C6098] = 5;
            File.WriteAllBytes(BaseSave.SaveFile(saves), d);
            Check(GameLanguage.InSave(saves) == 5, "language: read from the save");
        }
    }
}
