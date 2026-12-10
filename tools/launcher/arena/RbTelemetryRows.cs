// (10/12, feat/rb-delay-telemetry) RbTelemetry's request body (no Core / Account: the launcher tests compile this file alone).
using System.Collections.Generic;
using System.Linq;
using System.Web.Script.Serialization;

namespace Arena
{
    public static partial class RbTelemetry
    {
        public const int MaxRows = 20;                   // rows per call (the RPC takes at most 20)
        static readonly JavaScriptSerializer Js = new JavaScriptSerializer { MaxJsonLength = 1 << 20 };

        /// <summary>the request body for the lines of the file: {"p_rows":[...],"p_product":"arena","p_version":..,"p_game_commit":..};
        /// lines that are not a JSON object of kind rb_match are dropped; the newest MaxRows kept. null: nothing to send.</summary>
        public static string Body(IEnumerable<string> lines, string version, string commit, out int rows)
        {
            var list = new List<object>();
            foreach (var l in lines)
            {
                if (string.IsNullOrWhiteSpace(l) || l.Length > 8000) continue;
                try
                {
                    var o = Js.Deserialize<Dictionary<string, object>>(l);
                    if (o == null || !o.TryGetValue("kind", out var k) || (k as string) != "rb_match") continue;
                    list.Add(o);
                }
                catch { }
            }
            if (list.Count > MaxRows) list = list.Skip(list.Count - MaxRows).ToList();
            rows = list.Count;
            if (rows == 0) return null;
            return Js.Serialize(new Dictionary<string, object> { { "p_rows", list }, { "p_product", "arena" }, { "p_version", version }, { "p_game_commit", commit } });
        }

    }
}
