// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/launcher-no-store) tests of tools/launcher/arena/CodecInstall.cs: no winget and no Microsoft Store must not throw
using System;
using System.ComponentModel;

namespace Arena.Tests
{
    static partial class Program
    {
        static void CodecTests()
        {
            string ran = "";
            Action<string> wingetOk = id => ran += "w" + id;
            Action<string> noWinget = id => throw new Win32Exception(2);          // what Process.Start("winget") throws without winget
            Action<string> storeOk = id => ran += "s" + id;
            Action<string> noStore = id => throw new Win32Exception(1155);        // no app for ms-windows-store://
            Check(CodecInstall.Run("A", wingetOk, storeOk) == CodecInstall.Result.Winget && ran == "wA", "winget there: winget only");
            ran = "";
            Check(CodecInstall.Run("B", noWinget, storeOk) == CodecInstall.Result.Store && ran == "sB", "no winget: the Store page");
            CodecInstall.Result r = CodecInstall.Result.Winget;
            bool threw = false;
            try { r = CodecInstall.Run("C", noWinget, noStore); } catch { threw = true; }
            Check(!threw && r == CodecInstall.Result.Failed, "no winget and no Store: Failed, no exception (crash d90a8595)");
            threw = false;
            try { r = CodecInstall.Run("D", id => throw new InvalidOperationException(), id => throw new NullReferenceException()); } catch { threw = true; }
            Check(!threw && r == CodecInstall.Result.Failed, "any other error: Failed, no exception");
            string t = CodecInstall.ManualText(new[] { "9N5TDP8VCMHS|Web Media Extensions", "9N4D0MSMP0PT|VP9 Video Extensions" });
            Check(t.Contains("- Web Media Extensions: https://apps.microsoft.com/detail/9N5TDP8VCMHS")
                  && t.Contains("- VP9 Video Extensions: https://apps.microsoft.com/detail/9N4D0MSMP0PT")
                  && t.Contains("winget") && t.Contains("Microsoft Store"), "manual text names both packages with their pages: " + t);
            Check(CodecInstall.ManualText(new[] { "9XYZ" }).Contains("- 9XYZ: https://apps.microsoft.com/detail/9XYZ"), "manual text without a name");
        }
    }
}
