// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.95) tests of tools/launcher/arena/PlayerCode.cs: the code after a player's name, a number today and letters later.
using System.Collections.Generic;
using System.Web.Script.Serialization;

namespace Arena.Tests
{
    static partial class Program
    {
        static void PlayerCodeTests()
        {
            foreach (var t in new[] {
                new[] { "{\"tag\":481}", "0481" }, new[] { "{\"tag\":7}", "0007" }, new[] { "{\"tag\":12345}", "12345" }, new[] { "{\"tag\":\"481\"}", "0481" },
                new[] { "{\"tag\":\"48K1\"}", "48K1" }, new[] { "{\"tag\":481,\"code\":\"48K1\"}", "48K1" }, new[] { "{\"tag\":481,\"code\":\"0481\"}", "0481" }, new[] { "{\"code\":\"K\"}", "K" },
                new[] { "{\"tag\":481,\"code\":null}", "0481" }, new[] { "{\"tag\":481,\"code\":\"\"}", "0481" }, new[] { "{\"tag\":481,\"code\":\"48k1\"}", "0481" }, new[] { "{\"tag\":481,\"code\":\"ABCDEFGHI\"}", "0481" },
                new[] { "{\"tag\":481,\"code\":{\"a\":1}}", "0481" }, new[] { "{\"tag\":\"<b>#\\n\"}", "0000" }, new[] { "{\"tag\":-5}", "0000" }, new[] { "{\"tag\":1.5}", "0000" }, new[] { "{\"tag\":99999999999}", "0000" },
                new[] { "{\"tag\":[1]}", "0000" }, new[] { "{\"tag\":true}", "0000" }, new[] { "{\"tag\":null}", "0000" }, new[] { "{}", "0000" } })
                Check(PlayerCode.Of(new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(t[0])) == t[1], "player code: " + t[0].Replace("\n", " ") + ": " + t[1]);
            Check(PlayerCode.Of(null) == "0000", "player code: no row: 0000");
        }
    }
}
