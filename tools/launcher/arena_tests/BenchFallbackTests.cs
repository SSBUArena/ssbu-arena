// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for BenchFallback (eligibility evaluation and automatic fallback retry ladder).
using System.Collections.Generic;

namespace Arena.Tests
{
    static partial class Program
    {
        static void BenchFallbackTests()
        {
            // ParseScale: valid, default, clamping
            Check(BenchFallback.ParseScale(null) == 1.0, "bench scale: null -> 1.0");
            Check(BenchFallback.ParseScale("") == 1.0, "bench scale: empty -> 1.0");
            Check(BenchFallback.ParseScale("bad") == 1.0, "bench scale: invalid -> 1.0");
            Check(BenchFallback.ParseScale("0") == 1.0, "bench scale: 0 -> 1.0");
            Check(BenchFallback.ParseScale("-0.5") == 1.0, "bench scale: negative -> 1.0");
            Check(BenchFallback.ParseScale("0.1") == 0.25, "bench scale: below min clamped to 0.25");
            Check(BenchFallback.ParseScale("4.0") == 2.0, "bench scale: above max clamped to 2.0");
            Check(BenchFallback.ParseScale("0.5") == 0.5, "bench scale: 0.5 parsed");
            Check(BenchFallback.ParseScale(" 1.25 ") == 1.25, "bench scale: trimmed 1.25 parsed");

            // Evaluate: pass and fail cases
            var goodM = new Dictionary<string, object> { { "fps_avg", 59.9 }, { "late_pct", 0.4 } };
            var goodRb = new Dictionary<string, object> { { "rb_over_pct", 0.8 }, { "late_pct", 1.2 } };
            var v = BenchFallback.Evaluate(goodM, goodRb);
            Check(v.Eligible && v.Reason == null, "bench eval: smooth 60 fps passes");

            v = BenchFallback.Evaluate(goodM, null);
            Check(v.Eligible, "bench eval: missing rollback section still passes if match is smooth");

            v = BenchFallback.Evaluate(null, goodRb);
            Check(!v.Eligible && v.Reason.Contains("not measured"), "bench eval: missing match fails");

            var slowM = new Dictionary<string, object> { { "fps_avg", 52.3 }, { "late_pct", 1.0 } };
            v = BenchFallback.Evaluate(slowM, goodRb);
            Check(!v.Eligible && v.Reason.Contains("52.3 fps"), "bench eval: low fps fails");

            var lateM = new Dictionary<string, object> { { "fps_avg", 59.5 }, { "late_pct", 3.5 } };
            v = BenchFallback.Evaluate(lateM, goodRb);
            Check(!v.Eligible && v.Reason.Contains("3.5% late"), "bench eval: high late_pct fails");

            var badRbOver = new Dictionary<string, object> { { "rb_over_pct", 6.2 }, { "late_pct", 1.0 } };
            v = BenchFallback.Evaluate(goodM, badRbOver);
            Check(!v.Eligible && v.Reason.Contains("6.2% rollback"), "bench eval: high rb_over_pct fails");

            var badRbLate = new Dictionary<string, object> { { "rb_over_pct", 1.0 }, { "late_pct", 7.4 } };
            v = BenchFallback.Evaluate(goodM, badRbLate);
            Check(!v.Eligible && v.Reason.Contains("7.4% late online"), "bench eval: high rollback late_pct fails");

            // Plan: baseline 1.0 + original bg -> [baseline, (0.5, black), (0.25, black)]
            var p = BenchFallback.Plan(1.0, 0, stagesAvailable: true);
            Check(p.Count == 3, "bench plan (1.0, orig): 3 attempts");
            Check(!p[0].IsFallback && p[0].Label == "current settings", "bench plan (1.0, orig): step 0 is baseline");
            Check(p[1].ResolutionScale == 0.5 && p[1].BlackStageBg, "bench plan (1.0, orig): step 1 is 0.5 + black");
            Check(p[2].ResolutionScale == 0.25 && p[2].BlackStageBg, "bench plan (1.0, orig): step 2 is 0.25 + black");

            // Plan: baseline 1.0 + already black -> [baseline, (0.5, false), (0.25, false)]
            p = BenchFallback.Plan(1.0, 1, stagesAvailable: true);
            Check(p.Count == 3 && p[1].ResolutionScale == 0.5 && !p[1].BlackStageBg && p[2].ResolutionScale == 0.25 && !p[2].BlackStageBg,
                "bench plan (1.0, black): lowers scale only");

            // Plan: baseline 0.5 + original bg -> [baseline, (null, black), (0.25, black)]
            p = BenchFallback.Plan(0.5, 0, stagesAvailable: true);
            Check(p.Count == 3 && p[1].ResolutionScale == null && p[1].BlackStageBg && p[2].ResolutionScale == 0.25 && p[2].BlackStageBg,
                "bench plan (0.5, orig): tries black bg first, then 0.25 + black");

            // Plan: baseline 0.5 + already black -> [baseline, (0.25, false)]
            p = BenchFallback.Plan(0.5, 1, stagesAvailable: true);
            Check(p.Count == 2 && p[1].ResolutionScale == 0.25 && !p[1].BlackStageBg,
                "bench plan (0.5, black): skips redundant 0.5 step");

            // Plan: baseline 0.25 + original bg -> [baseline, (null, black)]
            p = BenchFallback.Plan(0.25, 0, stagesAvailable: true);
            Check(p.Count == 2 && p[1].ResolutionScale == null && p[1].BlackStageBg,
                "bench plan (0.25, orig): tries black bg only");

            // Plan: baseline 0.25 + already black -> [baseline] (nothing lighter)
            p = BenchFallback.Plan(0.25, 1, stagesAvailable: true);
            Check(p.Count == 1 && !p[0].IsFallback, "bench plan (0.25, black): no fallback steps left");

            // Plan: stages unavailable -> still falls back on scale 0.5 -> 0.25 without BlackStageBg
            p = BenchFallback.Plan(1.0, 0, stagesAvailable: false);
            Check(p.Count == 3 && p[1].ResolutionScale == 0.5 && !p[1].BlackStageBg && p[2].ResolutionScale == 0.25 && !p[2].BlackStageBg,
                "bench plan (1.0, orig, no stages): scale-only fallback");

            // DescribeOverride labels
            Check(BenchFallback.DescribeOverride(new BenchOverride { ResolutionScale = 0.5, BlackStageBg = true }) == "0.5x resolution scale + black stage backgrounds",
                "bench label: scale + black");
            Check(BenchFallback.DescribeOverride(new BenchOverride { ResolutionScale = 0.25, BlackStageBg = false }) == "0.25x resolution scale",
                "bench label: scale only");
            Check(BenchFallback.DescribeOverride(new BenchOverride { ResolutionScale = null, BlackStageBg = true }) == "black stage backgrounds",
                "bench label: black only");

            // Fail-fast evaluation (phase 1 early abort has no match section)
            var ffRb = new Dictionary<string, object> { { "fps_avg", 38.4 }, { "late_pct", 71.2 } };
            v = BenchFallback.Evaluate(null, ffRb, failFast: true);
            Check(!v.Eligible && v.Reason.Contains("stopped early") && v.Reason.Contains("38.4 fps"), "bench eval: phase 1 fail-fast reports rollback fps");
            v = BenchFallback.Evaluate(slowM, goodRb, failFast: true);
            Check(!v.Eligible && v.Reason.Contains("stopped early") && v.Reason.Contains("52.3 fps"), "bench eval: phase 2 fail-fast reports match fps");

            // BenchPass gate rules
            var g = BenchPass.EvaluateGate(null, 1.0, 0, new[] { "NVIDIA GeForce RTX 4070" });
            Check(!g.Ok && g.Code == "no_pass", "bench pass: missing pass blocks");

            var pass1 = new BenchPassRecord { Eligible = true, ResolutionScale = 1.0, StageBg = 0, Gpu = "NVIDIA GeForce RTX 4070", FpsAvg = 60.0, LatePct = 0.1, When = "2027-01-01 18:00" };
            Check(BenchPass.EvaluateGate(pass1, 1.0, 0, new[] { "NVIDIA GeForce RTX 4070" }).Ok, "bench pass: exact match passes");
            Check(BenchPass.EvaluateGate(pass1, 0.5, 1, new[] { "NVIDIA GeForce RTX 4070" }).Ok, "bench pass: lowering scale & enabling black bg stays valid");
            g = BenchPass.EvaluateGate(pass1, 1.5, 0, new[] { "NVIDIA GeForce RTX 4070" });
            Check(!g.Ok && g.Code == "scale_raised", "bench pass: raising scale invalidates");
            g = BenchPass.EvaluateGate(pass1, 1.0, 0, new[] { "Intel(R) UHD Graphics 630" });
            Check(!g.Ok && g.Code == "gpu_changed", "bench pass: changed GPU invalidates");
            Check(BenchPass.EvaluateGate(pass1, 1.0, 0, new[] { "Intel(R) UHD Graphics 630", "NVIDIA GeForce RTX 4070" }).Ok, "bench pass: dual-GPU laptop still matches passing adapter");

            var passFallback = new BenchPassRecord { Eligible = true, ResolutionScale = 0.5, StageBg = 1, Gpu = "AMD Radeon RX 6600" };
            g = BenchPass.EvaluateGate(passFallback, 1.0, 0, new[] { "AMD Radeon RX 6600" });
            Check(!g.Ok && g.Code == "scale_raised", "bench pass: before Apply (1.0x vs 0.5x pass) still blocked");
            g = BenchPass.EvaluateGate(passFallback, 0.5, 0, new[] { "AMD Radeon RX 6600" });
            Check(!g.Ok && g.Code == "stage_bg_heavier", "bench pass: turning off required black stage bg invalidates");
            Check(BenchPass.EvaluateGate(passFallback, 0.5, 1, new[] { "AMD Radeon RX 6600" }).Ok, "bench pass: after Apply (0.5x + black bg) passes");
            Check(BenchPass.EvaluateGate(passFallback, 0.25, 1, new[] { "AMD Radeon RX 6600" }).Ok, "bench pass: 0.25x + black bg also covered by 0.5x + black bg pass");

            // BenchPass JSON round-trip (flat format readable by runtime/perf_bench.c)
            string json = BenchPass.Serialize(passFallback);
            Check(json.Contains("\"eligible\":true") && json.Contains("\"resolution_scale\":0.5") && json.Contains("\"stage_bg\":1"), "bench pass: flat JSON keys");
            var rt = BenchPass.Deserialize(json);
            Check(rt != null && rt.Eligible && rt.ResolutionScale == 0.5 && rt.StageBg == 1 && rt.Gpu == "AMD Radeon RX 6600", "bench pass: round-trip deserialize");

            // Protocol v2 benchmark additions
            Check((int)OsCode.BenchmarkRequired == 58 && OsProtocol.Name(OsCode.BenchmarkRequired) == "benchmark_required" && OsProtocol.ActionFor(OsCode.BenchmarkRequired) == "benchmark",
                "v2: BenchmarkRequired code 58 -> benchmark action");
            Check(System.Array.IndexOf(OsProtocol.Actions, "benchmark") >= 0, "v2: benchmark in Actions");
            var rsDef = OsSettingsSchema.Find("resolution_scale");
            Check(rsDef != null && rsDef.Type == "choice"
                  && OsSettingsSchema.Normalize(rsDef, "0.5", out _) == "0.5"
                  && OsSettingsSchema.Normalize(rsDef, "0.25", out _) == "0.25"
                  && OsSettingsSchema.Normalize(rsDef, 0.5m, out _) == "0.5"
                  && OsSettingsSchema.Normalize(rsDef, 0.5d, out _) == "0.5"
                  && OsSettingsSchema.Normalize(rsDef, "1.0", out _) == "1"
                  && OsSettingsSchema.Normalize(rsDef, "0.50", out _) == "0.5",
                "schema: resolution_scale choice accepts string, decimal, double, and trailing zeros");
            var bmDef = OsSettingsSchema.Find("benchmark");
            Check(bmDef != null && bmDef.Type == "action" && bmDef.Action == "benchmark", "schema: benchmark action");
        }
    }
}
