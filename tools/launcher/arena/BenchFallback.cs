// SPDX-License-Identifier: GPL-3.0-or-later
// Eligibility evaluation and automatic fallback ladder for the performance benchmark.
// When a player's current graphics settings fall short of the 60 fps target, the launcher
// retries with progressively lighter temporary overrides (0.5x scale + black stage backgrounds,
// then 0.25x scale + black stage backgrounds) without modifying graphics.ini or launcher.ini.
using System;
using System.Collections.Generic;
using System.Globalization;

namespace Arena
{
    public sealed class BenchOverride
    {
        public double? ResolutionScale;      // null: use graphics.ini as-is; else SSBU_VK_SCALE
        public bool BlackStageBg;            // true: force SSBU_STAGE_BG=off for this attempt
        public bool IsFallback => ResolutionScale.HasValue || BlackStageBg;
        public string Label => BenchFallback.DescribeOverride(this);
    }

    public sealed class BenchVerdictInfo
    {
        public bool Eligible;
        public string Reason;
    }

    public static class BenchFallback
    {
        public const double MinMatchFps = 59.0;
        public const double MaxMatchLatePct = 2.0;
        public const double MaxRollbackOverPct = 5.0;
        public const double MaxRollbackLatePct = 6.0;
        public static readonly double[] FallbackScales = { 0.5, 0.25 };

        /// <summary>SSBU_BENCH_RETRY=0 disables automatic fallback retries (single baseline run only)</summary>
        public static bool RetryEnabled => Environment.GetEnvironmentVariable("SSBU_BENCH_RETRY") != "0";

        /// <summary>parses graphics.ini resolution_scale using the same bounds as runtime/nvn_vk_draw.c rs_scale()</summary>
        public static double ParseScale(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return 1.0;
            if (!double.TryParse(raw.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out double v) || double.IsNaN(v) || double.IsInfinity(v) || v <= 0)
                return 1.0;
            if (v < 0.25) return 0.25;
            if (v > 2.0) return 2.0;
            return v;
        }

        static double Num(Dictionary<string, object> d, string k)
        {
            if (d == null || !d.TryGetValue(k, out var v) || v == null) return double.NaN;
            try { return Convert.ToDouble(v, CultureInfo.InvariantCulture); } catch { return double.NaN; }
        }

        /// <summary>decides whether a benchmark run meets the online eligibility bar</summary>
        public static BenchVerdictInfo Evaluate(Dictionary<string, object> match, Dictionary<string, object> rollback, bool failFast = false)
        {
            double fps = Num(match, "fps_avg");
            double late = Num(match, "late_pct");
            if (failFast)
            {
                // When fail-fast triggers in phase 1 (rollback), phase 2 (match) was not run yet.
                double efps = !double.IsNaN(fps) ? fps : Num(rollback, "fps_avg");
                double elate = !double.IsNaN(late) ? late : Num(rollback, "late_pct");
                var ffReasons = new List<string>();
                if (!double.IsNaN(efps))
                    ffReasons.Add("stopped early at " + efps.ToString("0.0", CultureInfo.InvariantCulture) + " fps (need " + MinMatchFps.ToString("0", CultureInfo.InvariantCulture) + "+)");
                else
                    ffReasons.Add("stopped early (could not hold 60 fps)");
                if (!double.IsNaN(elate) && elate >= MaxMatchLatePct)
                    ffReasons.Add(elate.ToString("0.0", CultureInfo.InvariantCulture) + "% late frames");
                return new BenchVerdictInfo { Eligible = false, Reason = string.Join("; ", ffReasons) };
            }

            if (double.IsNaN(fps) || double.IsNaN(late))
                return new BenchVerdictInfo { Eligible = false, Reason = "match was not measured" };

            var reasons = new List<string>();
            if (fps < MinMatchFps)
                reasons.Add("match averaged " + fps.ToString("0.0", CultureInfo.InvariantCulture) + " fps (need " + MinMatchFps.ToString("0", CultureInfo.InvariantCulture) + "+)");
            if (late >= MaxMatchLatePct)
                reasons.Add(late.ToString("0.0", CultureInfo.InvariantCulture) + "% late match frames (need < " + MaxMatchLatePct.ToString("0", CultureInfo.InvariantCulture) + "%)");

            double rbOver = Num(rollback, "rb_over_pct");
            double rbLate = Num(rollback, "late_pct");
            if (!double.IsNaN(rbOver) && rbOver >= MaxRollbackOverPct)
                reasons.Add(rbOver.ToString("0.0", CultureInfo.InvariantCulture) + "% rollback ticks over 1 frame (need < " + MaxRollbackOverPct.ToString("0", CultureInfo.InvariantCulture) + "%)");
            if (!double.IsNaN(rbLate) && rbLate >= MaxRollbackLatePct)
                reasons.Add(rbLate.ToString("0.0", CultureInfo.InvariantCulture) + "% late online frames (need < " + MaxRollbackLatePct.ToString("0", CultureInfo.InvariantCulture) + "%)");

            return new BenchVerdictInfo
            {
                Eligible = reasons.Count == 0,
                Reason = reasons.Count == 0 ? null : string.Join("; ", reasons),
            };
        }

        /// <summary>builds the ordered attempt plan: index 0 is always the player's current settings, followed by strictly
        /// lighter fallback combinations (0.5x scale + black backgrounds, then 0.25x scale + black backgrounds)</summary>
        public static List<BenchOverride> Plan(double currentScale, int currentStageBg, bool stagesAvailable = true)
        {
            double clamped = double.IsNaN(currentScale) || double.IsInfinity(currentScale) || currentScale <= 0 ? 1.0 :
                             currentScale < 0.25 ? 0.25 : currentScale > 2.0 ? 2.0 : currentScale;
            bool alreadyBlack = currentStageBg == 1;
            var plan = new List<BenchOverride> { new BenchOverride { ResolutionScale = null, BlackStageBg = false } };

            double lastScale = clamped;
            bool lastBlack = alreadyBlack;
            foreach (double target in FallbackScales)
            {
                double nextScale = Math.Min(lastScale, target);
                bool nextBlack = lastBlack || stagesAvailable;
                bool scaleDropped = nextScale < lastScale - 0.001;
                bool bgTurnedBlack = nextBlack && !lastBlack;
                if (!scaleDropped && !bgTurnedBlack) continue;

                plan.Add(new BenchOverride
                {
                    ResolutionScale = nextScale < clamped - 0.001 ? (double?)nextScale : null,
                    BlackStageBg = nextBlack && !alreadyBlack,
                });
                lastScale = nextScale;
                lastBlack = nextBlack;
            }
            return plan;
        }

        public static string DescribeOverride(BenchOverride ov)
        {
            if (ov == null || !ov.IsFallback) return "current settings";
            var parts = new List<string>();
            if (ov.ResolutionScale.HasValue)
                parts.Add(ov.ResolutionScale.Value.ToString("0.##", CultureInfo.InvariantCulture) + "x resolution scale");
            if (ov.BlackStageBg)
                parts.Add("black stage backgrounds");
            return string.Join(" + ", parts);
        }
    }
}
