// SPDX-License-Identifier: GPL-3.0-or-later
// (10/12, rb-delay-telemetry) tests of tools/launcher/arena/RbTelemetryRows.cs: the rb_match_add request body
using System.Collections.Generic;
using System.Linq;
using System.Web.Script.Serialization;

namespace Arena.Tests
{
    static partial class Program
    {
        static void RbTelemetryTests()
        {
            var js = new JavaScriptSerializer();
            string line = "{\"v\":1,\"kind\":\"rb_match\",\"mid\":\"1234abcd\",\"player\":1,\"delay\":{\"played\":4},\"late\":{\"lo\":2,\"all\":[1,5,3]}}";
            Check(RbTelemetry.Body(new string[0], "0.2.87", "abc", out int n0) == null && n0 == 0, "rb telemetry: no lines, nothing to send");
            Check(RbTelemetry.Body(new[] { "", "not json", "{\"kind\":\"other\"}", "[1,2]" }, "0.2.87", null, out int n1) == null && n1 == 0, "rb telemetry: bad / other lines dropped");
            string b = RbTelemetry.Body(new[] { line, "garbage", line }, "0.2.87", "abc123", out int n2);
            Check(b != null && n2 == 2, "rb telemetry: two good lines");
            var o = js.Deserialize<Dictionary<string, object>>(b);
            Check((string)o["p_product"] == "arena" && (string)o["p_version"] == "0.2.87" && (string)o["p_game_commit"] == "abc123", "rb telemetry: product, version, commit");
            var rows = ((System.Collections.ArrayList)o["p_rows"]).Cast<Dictionary<string, object>>().ToList();
            Check(rows.Count == 2 && (string)rows[0]["mid"] == "1234abcd" && ((Dictionary<string, object>)rows[0]["delay"])["played"].ToString() == "4", "rb telemetry: rows kept as they are");
            var many = Enumerable.Range(0, 30).Select(i => line.Replace("\"player\":1", "\"player\":" + i)).ToArray();
            b = RbTelemetry.Body(many, "x", null, out int n3);
            rows = ((System.Collections.ArrayList)js.Deserialize<Dictionary<string, object>>(b)["p_rows"]).Cast<Dictionary<string, object>>().ToList();
            Check(n3 == RbTelemetry.MaxRows && rows.Count == 20 && rows[0]["player"].ToString() == "10" && rows[19]["player"].ToString() == "29", "rb telemetry: the newest 20 lines only");
            Check(RbTelemetry.Body(new[] { "{\"kind\":\"rb_match\",\"x\":\"" + new string('a', 9000) + "\"}" }, "x", null, out int n4) == null && n4 == 0, "rb telemetry: an oversized line dropped");
        }
    }
}
