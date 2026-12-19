// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.93) the detail line of a game update (UpdateWindow, MainWindow.UpdateLine) during a long compile. install.py sends, about
// every 15 s, {"ev":"progress","id":"compile","done":N,"total":M,"est":false} with the files compiled so far (est:true = seconds
// against its estimate instead). The bar gives the compile only 1 of ~23 steps, so the NEON update's 13-minute full recompile
// moved it from 60 % to 67 %: players could think it was stuck. The count shows it is not.
// Tests: tools/launcher/arena_tests (UpdateProgressTests.cs).
using System;
using System.Collections.Generic;
using System.Globalization;

namespace Arena
{
    public static class UpdateProgress
    {
        /// <summary>"Rebuilding the game: N / M files" for a compile progress event that counts files; null for any other line
        /// (the detail then keeps the step's name)</summary>
        public static string Detail(string ev, string id, IDictionary<string, string> v)
        {
            if (ev != "progress" || id != "compile" || v == null) return null;
            if (!v.TryGetValue("est", out var est) || est != "false") return null;      // seconds, not files
            if (!v.TryGetValue("done", out var ds) || !v.TryGetValue("total", out var ts)) return null;
            if (!double.TryParse(ds, NumberStyles.Float, CultureInfo.InvariantCulture, out var done)
                || !double.TryParse(ts, NumberStyles.Float, CultureInfo.InvariantCulture, out var total) || total < 1) return null;
            long t = (long)total, d = Math.Max(0, Math.Min((long)done, t));
            return string.Format(CultureInfo.InvariantCulture, "Rebuilding the game: {0} / {1} files", d, t);
        }
    }
}
