// SPDX-License-Identifier: GPL-3.0-or-later
// tests of tools/launcher/arena/SharedDlc.cs: DLC given to OpenSmash Ultimate after Arena's setup
using System;
using System.IO;
using System.Linq;

namespace Arena.Tests
{
    static partial class Program
    {
        static void SharedDlcTests()
        {
            string root = Path.Combine(Tmp, "dlc os"), dir = Path.Combine(Tmp, "dlc arena"), f = Path.Combine(dir, "dlc.txt"), cfg = Path.Combine(root, @"dump\modules\aoc.cfg");
            Directory.CreateDirectory(Path.GetDirectoryName(cfg)); Directory.CreateDirectory(dir);
            string log = "";
            Action play = () => SharedDlc.BeforePlay(f, root, s => log += s + "\n");
            Func<string[]> rows = () => File.ReadAllLines(f).Where(l => !l.StartsWith("#")).ToArray();

            File.WriteAllLines(f, new[] { "# mine", "0x001   # Joker é", "2", "01006A800016F010" });
            var before = File.ReadAllBytes(f);
            play();
            Check(File.ReadAllBytes(f).SequenceEqual(before) && log == "", "no aoc.cfg: dlc.txt unchanged");
            File.WriteAllLines(cfg, new[] { "# add-on content of 01006A800016E000: <index> <title id> <version>", "1 01006A800016F001 v1 needs application v4", "2 01006A800016F002 v1",
                "16 01006A800016F010 v1", "not a line", "7 0100000000001007 v1" });
            play();
            Check(File.ReadAllBytes(f).SequenceEqual(before), "everything there already (0x, decimal, whole id): dlc.txt unchanged");
            File.AppendAllText(cfg, "3 01006A800016F003 v2 needs application v10\r\n");
            play();
            var l3 = File.ReadAllLines(f);
            Check(l3.Length == 5 && l3[1] == "0x001   # Joker é" && l3[4].StartsWith("0x003   #") && log.Contains("1 add-on"), "one more in OpenSmash: added, the player's own lines kept");
            play();
            Check(File.ReadAllLines(f).Length == 5, "a second start adds nothing");

            var off = File.ReadAllLines(f).Select(l => l.StartsWith("0x003") ? "#off " + l : l == "2" ? "  #off 2" : l).ToArray();      // as the F1 menu writes it
            File.WriteAllLines(f, off); before = File.ReadAllBytes(f); play();
            Check(File.ReadAllBytes(f).SequenceEqual(before) && off.Count(l => l.Contains("#off ")) == 2, "two entries turned off in the F1 menu: they stay off, dlc.txt unchanged");

            Environment.SetEnvironmentVariable("SSBU_SHARED_DLC", "0");
            File.Delete(f); play();
            Check(!File.Exists(f), "SSBU_SHARED_DLC=0: off");
            Environment.SetEnvironmentVariable("SSBU_SHARED_DLC", null);
            File.WriteAllText(SharedDlc.OffMark(f), ""); play();
            Check(!File.Exists(f), "after Clear DLC nothing comes back");
            File.Delete(SharedDlc.OffMark(f)); play();
            Check(rows().Length == 4, "no dlc.txt yet: made from OpenSmash's list");

            log = ""; before = File.ReadAllBytes(f); File.AppendAllText(cfg, "4 01006A800016F004 v2\r\n");
            using (new FileStream(cfg, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) play();
            Check(File.ReadAllBytes(f).SequenceEqual(before) && log.Contains("not read"), "aoc.cfg cannot be read: a line in the log, no error, dlc.txt unchanged");
            SharedDlc.BeforePlay(f, null, s => log = "called"); Check(log != "called", "not a shared install: nothing");
        }
    }
}
