// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.95) The code after a player's name (Name#0481), as text: a number today (profiles.tag, the boards' tag), four characters that
// may be letters later (Name#48K1). The server's answer is read as it is, no new column is asked for: "code" where the answer has a
// usable one, else "tag", a number or a text. An older launcher made a number of it and a letter would have refused the sign-in.
using System.Collections.Generic;
using System.Globalization;
using System.Linq;

namespace Arena
{
    static class PlayerCode
    {
        /// <summary>what is shown when the server gives none, as for a tag 0</summary>
        public const string None = "0000";

        /// <summary>the player's code in a row of the server's answer (JavaScriptSerializer's dictionaries); never throws</summary>
        public static string Of(IDictionary<string, object> row)
        {
            if (row == null) return None;
            return (row.TryGetValue("code", out object c) ? Usable(c) : null) ?? (row.TryGetValue("tag", out object t) ? Usable(t) : null) ?? None;
        }

        /// <summary>1 to 8 characters A-Z and 0-9, digits alone written with at least four of them (7 and "7" are 0007); null: not a code</summary>
        static string Usable(object v)
        {
            string s = v is string text ? text : v is int || v is long || v is decimal ? System.Convert.ToString(v, CultureInfo.InvariantCulture) : null;
            if (string.IsNullOrEmpty(s) || s.Length > 8 || !s.All(x => x >= '0' && x <= '9' || x >= 'A' && x <= 'Z')) return null;
            return s.All(x => x <= '9') ? s.PadLeft(4, '0') : s;
        }
    }
}
