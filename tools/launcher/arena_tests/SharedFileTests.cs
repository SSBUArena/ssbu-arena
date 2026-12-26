// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.93) tests of tools/launcher/arena/SharedFile.cs: an ini file another process holds open (report 7820747b)
using System;
using System.IO;
using System.Text;
using System.Threading;

namespace Arena.Tests
{
    static partial class Program
    {
        static void SharedFileTests()
        {
            string f = Path.Combine(Tmp, "controllers.ini");
            File.WriteAllLines(f, new[] { "[general]", "deadzone = 0.15" }, Encoding.ASCII);
            // held open for writing as File.WriteAllLines does (FileShare.Read): File.ReadAllLines fails, the shared read does not
            using (new FileStream(f, FileMode.Open, FileAccess.Write, FileShare.Read))
            {
                bool old = false;
                try { File.ReadAllLines(f); } catch (IOException) { old = true; }
                Check(old, "File.ReadAllLines fails on a file open for writing (the 7820747b case)");
                string[] l = null;
                try { l = SharedFile.ReadAllLines(f); } catch (IOException) { }
                Check(l != null && l.Length == 2 && l[1] == "deadzone = 0.15", "shared read of a file open for writing");
            }
            // locked outright for ~300 ms: the read and the write wait for it
            var t = new Thread(() => { using (new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) Thread.Sleep(300); });
            t.Start(); Thread.Sleep(50);
            string[] r = null;
            try { r = SharedFile.ReadAllLines(f); } catch (IOException) { }
            Check(r != null && r.Length == 2, "read waits for a short lock");
            t.Join();
            t = new Thread(() => { using (new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) Thread.Sleep(300); });
            t.Start(); Thread.Sleep(50);
            bool wrote = false;
            try { SharedFile.WriteAllLines(f, new[] { "[general]", "deadzone = 0.20" }, Encoding.ASCII); wrote = true; } catch (IOException) { }
            t.Join();
            Check(wrote && File.ReadAllLines(f)[1] == "deadzone = 0.20", "write waits for a short lock");
            // locked for good: the same IOException as before, after about a second (no defaults)
            using (new FileStream(f, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
            {
                var w = System.Diagnostics.Stopwatch.StartNew();
                bool threw = false;
                try { SharedFile.ReadAllLines(f); } catch (IOException) { threw = true; }
                Check(threw && w.ElapsedMilliseconds >= 700 && w.ElapsedMilliseconds < 5000, "a lock that stays: IOException after ~1 s (" + w.ElapsedMilliseconds + " ms)");
            }
            // a missing file: at once, as File.ReadAllLines
            bool nf = false;
            var w2 = System.Diagnostics.Stopwatch.StartNew();
            try { SharedFile.ReadAllLines(Path.Combine(Tmp, "none.ini")); } catch (FileNotFoundException) { nf = true; }
            Check(nf && w2.ElapsedMilliseconds < 500, "missing file: FileNotFoundException at once");
            // UTF-8 with a byte-order mark, as File.ReadAllLines
            File.WriteAllText(f, "[a]\r\nk = è\r\n", new UTF8Encoding(true));
            var u = SharedFile.ReadAllLines(f);
            Check(u.Length == 2 && u[0] == "[a]" && u[1] == "k = è", "UTF-8 byte-order mark read as File.ReadAllLines");
            File.Delete(f);
        }
    }
}
