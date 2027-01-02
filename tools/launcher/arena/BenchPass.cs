// SPDX-License-Identifier: GPL-3.0-or-later
// Benchmark pass stamp (build\benchmark\pass.json) and pre-queue gate evaluation.
// Pure logic in EvaluateGate so arena_tests can test every invalidation rule without an install.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;

namespace Arena
{
    public sealed class BenchPassRecord
    {
        public int Format = 1;
        public bool Eligible;
        public double ResolutionScale = 1.0;
        public int StageBg;          // 0 original, 1 black, 2 custom
        public string Gpu;
        public double FpsAvg;
        public double LatePct;
        public string When;
    }

    public sealed class BenchPassCheck
    {
        public bool Ok;
        public string Code;          // null when Ok; else "no_pass" | "scale_raised" | "stage_bg_heavier" | "gpu_changed"
        public string Reason;
    }

    public static class BenchPass
    {
        static readonly JavaScriptSerializer Js = new JavaScriptSerializer();

        /// <summary>SSBU_BENCH_GATE=0 disables the pre-online benchmark gate (for developer testing)</summary>
        public static bool GateEnabled => Environment.GetEnvironmentVariable("SSBU_BENCH_GATE") != "0";

        /// <summary>evaluates whether a stored benchmark pass still covers the player's current graphics settings and GPU.
        /// Lowering settings never invalidates a pass; making settings heavier or changing GPU hardware does.</summary>
        public static BenchPassCheck EvaluateGate(BenchPassRecord pass, double currentScale, int currentStageBg, IEnumerable<string> presentGpus = null)
        {
            if (pass == null || !pass.Eligible)
                return new BenchPassCheck
                {
                    Ok = false,
                    Code = "no_pass",
                    Reason = "Online play requires a passing 60 FPS benchmark on this PC.",
                };

            double curScale = BenchFallback.ParseScale(currentScale.ToString("0.###", CultureInfo.InvariantCulture));
            double passScale = BenchFallback.ParseScale(pass.ResolutionScale.ToString("0.###", CultureInfo.InvariantCulture));
            if (curScale > passScale + 0.001)
                return new BenchPassCheck
                {
                    Ok = false,
                    Code = "scale_raised",
                    Reason = "Resolution scale (" + curScale.ToString("0.##", CultureInfo.InvariantCulture) + "x) is higher than what passed the benchmark ("
                             + passScale.ToString("0.##", CultureInfo.InvariantCulture) + "x). Lower it back or re-run the benchmark.",
                };

            if (pass.StageBg == 1 && currentStageBg != 1)
                return new BenchPassCheck
                {
                    Ok = false,
                    Code = "stage_bg_heavier",
                    Reason = "Black stage backgrounds were required to pass the benchmark. Turn them back on or re-run the benchmark.",
                };

            if (!string.IsNullOrWhiteSpace(pass.Gpu) && pass.Gpu.Trim() != "?" && presentGpus != null)
            {
                var list = presentGpus.Where(g => !string.IsNullOrWhiteSpace(g)).Select(g => g.Trim()).ToList();
                if (list.Count > 0 && !GpuMatchesAny(pass.Gpu.Trim(), list))
                    return new BenchPassCheck
                    {
                        Ok = false,
                        Code = "gpu_changed",
                        Reason = "Your graphics hardware changed since the last benchmark (" + pass.Gpu.Trim() + "). Re-run the benchmark.",
                    };
            }

            return new BenchPassCheck { Ok = true };
        }

        public static bool GpuMatchesAny(string passGpu, IEnumerable<string> adapters)
        {
            if (string.IsNullOrWhiteSpace(passGpu) || adapters == null) return true;
            string p = passGpu.Trim();
            foreach (var a in adapters)
            {
                if (string.IsNullOrWhiteSpace(a)) continue;
                string t = a.Trim();
                if (t.IndexOf(p, StringComparison.OrdinalIgnoreCase) >= 0 || p.IndexOf(t, StringComparison.OrdinalIgnoreCase) >= 0)
                    return true;
            }
            return false;
        }

        /// <summary>fast (<1 ms) list of installed display adapter names from the Windows registry (no WMI latency)</summary>
        public static List<string> InstalledGpus()
        {
            var res = new List<string>();
            try
            {
                using (var cls = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}"))
                {
                    if (cls == null) return res;
                    foreach (var sub in cls.GetSubKeyNames())
                    {
                        if (sub.Length != 4 || !sub.All(char.IsDigit)) continue;
                        try
                        {
                            using (var k = cls.OpenSubKey(sub))
                            {
                                string desc = k?.GetValue("DriverDesc")?.ToString();
                                if (!string.IsNullOrWhiteSpace(desc)) res.Add(desc.Trim());
                            }
                        }
                        catch { }
                    }
                }
            }
            catch { }
            return res;
        }

        public static int ParseStageBg(string s)
        {
            if (string.IsNullOrWhiteSpace(s)) return 0;
            string t = s.Trim().ToLowerInvariant();
            if (t == "black" || t == "off" || t == "1") return 1;
            if (t == "custom" || t == "2") return 2;
            return 0;
        }

        /// <summary>serializes a BenchPassRecord into a compact flat JSON line that both C# and runtime/perf_bench.c parse</summary>
        public static string Serialize(BenchPassRecord r)
        {
            if (r == null) return "{}";
            var d = new Dictionary<string, object>
            {
                { "format", r.Format },
                { "eligible", r.Eligible },
                { "resolution_scale", Math.Round(r.ResolutionScale, 3) },
                { "stage_bg", r.StageBg },
                { "gpu", r.Gpu ?? "" },
                { "fps_avg", Math.Round(r.FpsAvg, 2) },
                { "late_pct", Math.Round(r.LatePct, 2) },
                { "when", r.When ?? "" },
            };
            return OsProtocol.Json(d);
        }

        public static BenchPassRecord Deserialize(string json)
        {
            if (string.IsNullOrWhiteSpace(json)) return null;
            try
            {
                var d = Js.Deserialize<Dictionary<string, object>>(json);
                if (d == null) return null;
                var r = new BenchPassRecord();
                if (d.TryGetValue("format", out var fv) && fv != null) r.Format = Convert.ToInt32(fv, CultureInfo.InvariantCulture);
                if (d.TryGetValue("eligible", out var ev) && ev is bool eb) r.Eligible = eb;
                if (d.TryGetValue("resolution_scale", out var sv) && sv != null) r.ResolutionScale = BenchFallback.ParseScale(Convert.ToString(sv, CultureInfo.InvariantCulture));
                if (d.TryGetValue("stage_bg", out var bv) && bv != null) r.StageBg = ParseStageBg(Convert.ToString(bv, CultureInfo.InvariantCulture));
                if (d.TryGetValue("gpu", out var gv) && gv != null) r.Gpu = Convert.ToString(gv, CultureInfo.InvariantCulture);
                if (d.TryGetValue("fps_avg", out var fpsv) && fpsv != null) r.FpsAvg = Convert.ToDouble(fpsv, CultureInfo.InvariantCulture);
                if (d.TryGetValue("late_pct", out var lv) && lv != null) r.LatePct = Convert.ToDouble(lv, CultureInfo.InvariantCulture);
                if (d.TryGetValue("when", out var wv) && wv != null) r.When = Convert.ToString(wv, CultureInfo.InvariantCulture);
                return r;
            }
            catch { return null; }
        }

        public static BenchPassRecord Load(string path)
        {
            try { return File.Exists(path) ? Deserialize(File.ReadAllText(path, Encoding.UTF8)) : null; }
            catch { return null; }
        }

        public static void Save(string path, BenchPassRecord r)
        {
            if (string.IsNullOrEmpty(path) || r == null) return;
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            string tmp = path + ".tmp";
            File.WriteAllText(tmp, Serialize(r) + "\n", new UTF8Encoding(false));
            if (File.Exists(path)) File.Delete(path);
            File.Move(tmp, path);
        }

        public static void Clear(string path)
        {
            try { if (!string.IsNullOrEmpty(path) && File.Exists(path)) File.Delete(path); } catch { }
        }
    }
}
