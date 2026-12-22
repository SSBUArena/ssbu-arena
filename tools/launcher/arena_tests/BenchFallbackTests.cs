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
        }
    }
}
