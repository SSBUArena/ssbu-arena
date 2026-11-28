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
        }
    }
}
