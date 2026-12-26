// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.93) tests of tools/launcher/arena/UpdateProgress.cs: the file count of a long compile in the update's detail line
using System.Collections.Generic;

namespace Arena.Tests
{
    static partial class Program
    {
        static void UpdateProgressTests()
        {
            // the fields as MainWindow.UpdField gives them from install.py's "##ssbu {json}" line
            Dictionary<string, string> V(string done, string total, string est)
            {
                var v = new Dictionary<string, string> { { "ev", "progress" }, { "id", "compile" } };
                if (done != null) v["done"] = done;
                if (total != null) v["total"] = total;
                if (est != null) v["est"] = est;
                return v;
            }
            Check(UpdateProgress.Detail("progress", "compile", V("312", "1161", "false")) == "Rebuilding the game: 312 / 1161 files", "compile files counted");
            Check(UpdateProgress.Detail("progress", "compile", V("0", "1161", "false")) == "Rebuilding the game: 0 / 1161 files", "compile start");
            Check(UpdateProgress.Detail("progress", "compile", V("1200", "1161", "false")) == "Rebuilding the game: 1161 / 1161 files", "never past the total");
            Check(UpdateProgress.Detail("progress", "compile", V("700", "2660", "true")) == null, "est:true = seconds, not files: no count");
            Check(UpdateProgress.Detail("progress", "compile", V("700", "2660", null)) == null, "no est field: no count");
            Check(UpdateProgress.Detail("progress", "lift", V("10", "60", "false")) == null, "other steps: no count");
            Check(UpdateProgress.Detail("step", "compile", V("10", "60", "false")) == null, "step lines: no count");
            Check(UpdateProgress.Detail("progress", "compile", V("5", "0", "false")) == null, "total 0: no count");
            Check(UpdateProgress.Detail("progress", "compile", V("x", "10", "false")) == null, "not a number: no count");
            Check(UpdateProgress.Detail("progress", "compile", null) == null, "no fields: no count");
            // the real line of install.py through the launcher's own field regex
            var line = "##ssbu {\"ev\": \"progress\", \"id\": \"compile\", \"done\": 40, \"total\": 1161, \"est\": false}";
            var f = new Dictionary<string, string>();
            foreach (System.Text.RegularExpressions.Match m in Fields.Matches(line))
                f[m.Groups[1].Value] = m.Groups[2].Success ? m.Groups[2].Value : m.Groups[3].Success ? m.Groups[3].Value : m.Groups[4].Value;
            Check(UpdateProgress.Detail(f["ev"], f["id"], f) == "Rebuilding the game: 40 / 1161 files", "install.py's own line");
        }

        // a copy of MainWindow.UpdField (MainWindow is WPF: not in this project)
        static readonly System.Text.RegularExpressions.Regex Fields = new System.Text.RegularExpressions.Regex("\"(\\w+)\":\\s*(?:\"([^\"]*)\"|(-?[\\d.]+)|(true|false))");
    }
}
