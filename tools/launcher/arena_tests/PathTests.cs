// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/root-path-0279) tests of tools/launcher/arena/Paths.cs
using System;
using System.IO;

namespace Arena.Tests
{
    static partial class Program
    {
        static void PathTests()
        {
            Check(Paths.DirNoSlash(@"D:\") == @"D:\", @"a drive's root keeps its backslash: D:\");
            Check(Paths.DirNoSlash(@"D:\\") == @"D:\", @"D:\ -> D:\");
            Check(Paths.DirNoSlash(@"D:\SSBU Arena\") == @"D:\SSBU Arena", "a folder loses its trailing backslash");
            Check(Paths.DirNoSlash(@"D:\SSBU Arena") == @"D:\SSBU Arena", "a folder without one is kept");
            Check(Path.Combine(Paths.DirNoSlash(@"D:\"), @"characters\competitive") == @"D:\characters\competitive", @"the join at a drive's root: D:\characters\competitive");
            Check(Paths.DirNoSlash(null) == null, "null stays null");
            Environment.SetEnvironmentVariable("SSBU_ARENA_ROOT_PATH", "0");
            Check(Paths.DirNoSlash(@"D:\") == "D:", "SSBU_ARENA_ROOT_PATH=0: as 0.2.78 (D:)");
            Environment.SetEnvironmentVariable("SSBU_ARENA_ROOT_PATH", null);
            RepairTests();
        }

        /// <summary>launcher.ini and the accents of a path (escapes: this file is ASCII): written and read back, and a value that 0.2.92 broke</summary>
        static void RepairTests()
        {
            string user = "Mu\u00f1oz \u00c1vila", def = @"C:\Users\" + user + @"\Documents\SSBU Arena\build\saves", broken = @"C:\Users\Mu?oz ?vila\Documents\SSBU Arena\build\saves";
            string ini = Path.Combine(Tmp, "launcher.ini");
            SharedFile.WriteAllLines(ini, new[] { "saves = " + def }, System.Text.Encoding.ASCII);
            Check(SharedFile.ReadAllLines(ini)[0] == "saves = " + broken, "written as ASCII (0.2.92): the accents become ?");
            SharedFile.WriteAllLines(ini, new[] { "saves = " + def }, SharedFile.Ini);
            Check(SharedFile.ReadAllLines(ini)[0] == "saves = " + def, "written as SharedFile.Ini: the accents are kept");
            SharedFile.WriteAllLines(ini, new[] { "a = b" }, SharedFile.Ini);
            Check(File.ReadAllBytes(ini).Length == 7, "SharedFile.Ini: plain text gives the same bytes as ASCII, no byte-order mark");
            File.Delete(ini);

            Check(Paths.Repair(null, def) == def, "no save folder set: the default");
            Check(Paths.Repair(@"D:\Saves", def) == @"D:\Saves", "a good folder is kept, also when it is not there");
            Check(Paths.Repair(def, @"D:\x") == def, "a good folder with accents is kept");
            Check(Paths.Repair(broken, def) == def, "the default folder written as ASCII: the default folder");
            string own = Path.Combine(Tmp, user, "saves");
            Directory.CreateDirectory(own);
            Check(Paths.Repair(Path.Combine(Tmp, "Mu?oz ?vila", "saves"), def) == own, "another folder written as ASCII: the one on the disk that fits");
            Check(Paths.Repair(Path.Combine(Tmp, "Mu?oz ?vil?", "saves"), def) == def, "a ? in the place of a plain letter does not fit: the default");
            Directory.CreateDirectory(Path.Combine(Tmp, "Mu\u00f3oz \u00c0vila"));
            Check(Paths.Repair(Path.Combine(Tmp, "Mu?oz ?vila", "saves"), def) == def, "two folders fit: the default, no guess");
            Check(Paths.Repair(@"Q:\no such\Mu?oz\saves", def) == def, "a drive that is not there: the default");
            Check(BaseSave.Writable(broken) != null, "0.2.92's value: PLAY stops (code 41)");
            Check(BaseSave.Writable(own) == null, "a save folder with accents can be written");
        }
    }
}
