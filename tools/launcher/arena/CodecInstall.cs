// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/launcher-no-store) installing the opening movie's codecs: winget first, then the Microsoft Store page. On Windows without
// winget AND without the Store (LTSC / N editions, Store removed) opening the Store page threw a Win32Exception in the codec task
// and the launcher closed (crash d90a8595). Now nothing here throws: the caller gets Failed and shows ManualText.
// Tests: tools/launcher/arena_tests (CodecTests.cs).
using System;
using System.Collections.Generic;
using System.Linq;

namespace Arena
{
    public static class CodecInstall
    {
        public enum Result { Winget, Store, Failed }

        /// <summary>winget(id) runs winget (throws when winget is missing); openStore(id) opens the Store page (throws when there is
        /// no Store). Never throws.</summary>
        public static Result Run(string storeId, Action<string> winget, Action<string> openStore)
        {
            try { winget(storeId); return Result.Winget; }
            catch { }
            try { openStore(storeId); return Result.Store; }
            catch { return Result.Failed; }
        }

        /// <summary>what to install by hand; codecs = "storeId|name" as Core.CheckFiles gives them</summary>
        public static string ManualText(IEnumerable<string> codecs)
        {
            var lines = codecs.Select(c => { var p = c.Split('|'); string name = p.Length > 1 ? p[1] : p[0];
                return "- " + name + ": https://apps.microsoft.com/detail/" + p[0]; });
            return "Neither winget nor the Microsoft Store is available on this PC, so the launcher cannot install the video codecs " +
                   "the opening movie needs. Install them by hand from these pages (open them in a browser), then press PLAY again:\n" +
                   string.Join("\n", lines);
        }
    }
}
