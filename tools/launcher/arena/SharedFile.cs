// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.93) the game's ini files (controllers.ini, graphics.ini, launcher.ini) read and written while another process may have them
// open: the game, a second launcher (OpenSmash's Play starts one), an antivirus or a sync tool. File.ReadAllLines opens with
// FileShare.Read, which fails as soon as anyone holds the file open for writing: report 7820747b (0.2.90), "The process cannot access
// the file '...\build\config\controllers.ini' because it is being used by another process" in Core.Load at start-up, and the
// launcher closed. Reads now share read / write / delete (they see the file as it is) and every read or write tries again for about
// a second before giving up with the same IOException as before (never defaults: a later save would overwrite the player's file).
// Tests: tools/launcher/arena_tests (SharedFileTests.cs).
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Threading;

namespace Arena
{
    public static class SharedFile
    {
        internal static int Tries = 10, WaitMs = 100;      // about a second in all

        /// <summary>how the launcher writes the game's ini files: UTF-8 without a byte-order mark (what ReadAllLines reads, and the same bytes
        /// as before for plain text). They were written as ASCII: every letter with an accent became "?", also in the paths of launcher.ini
        /// (Paths.Repair) and in the device names of controllers.ini</summary>
        public static readonly Encoding Ini = new UTF8Encoding(false);

        static bool Busy(IOException e) => !(e is FileNotFoundException) && !(e is DirectoryNotFoundException);

        /// <summary>File.ReadAllLines (UTF-8, byte-order mark detected), shared with any writer, a few tries while the file is locked</summary>
        public static string[] ReadAllLines(string path)
        {
            for (int i = 1; ; i++)
            {
                try
                {
                    using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                    using (var r = new StreamReader(fs, Encoding.UTF8, true))
                    {
                        var l = new List<string>();
                        string s;
                        while ((s = r.ReadLine()) != null) l.Add(s);
                        return l.ToArray();
                    }
                }
                catch (IOException e) when (i < Tries && Busy(e)) { Thread.Sleep(WaitMs); }
            }
        }

        /// <summary>File.WriteAllLines, a few tries while the file is locked</summary>
        public static void WriteAllLines(string path, IEnumerable<string> lines, Encoding enc)
        {
            var all = new List<string>(lines);
            for (int i = 1; ; i++)
            {
                try { File.WriteAllLines(path, all, enc); return; }
                catch (IOException e) when (i < Tries && Busy(e)) { Thread.Sleep(WaitMs); }
            }
        }
    }
}
