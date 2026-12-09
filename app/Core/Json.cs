using System;
using System.Collections.Generic;
using System.Globalization;
using System.Web.Script.Serialization;

namespace NoHello.Core
{
    /// <summary>Thin helpers over JavaScriptSerializer (ships with .NET Framework, no extra dependency).</summary>
    internal static class Json
    {
        [ThreadStatic] private static JavaScriptSerializer _ser;

        private static JavaScriptSerializer Ser =>
            _ser ?? (_ser = new JavaScriptSerializer { MaxJsonLength = int.MaxValue, RecursionLimit = 32 });

        public static Dictionary<string, object> Parse(string line)
        {
            if (string.IsNullOrWhiteSpace(line)) return null;
            line = line.Trim();
            if (!line.StartsWith("{", StringComparison.Ordinal)) return null;
            try { return Ser.DeserializeObject(line) as Dictionary<string, object>; }
            catch { return null; }
        }

        public static string Str(this Dictionary<string, object> d, string key, string def = null)
            => d != null && d.TryGetValue(key, out var v) && v != null ? Convert.ToString(v, CultureInfo.InvariantCulture) : def;

        public static double Num(this Dictionary<string, object> d, string key, double def = 0)
        {
            if (d == null || !d.TryGetValue(key, out var v) || v == null) return def;
            try { return Convert.ToDouble(v, CultureInfo.InvariantCulture); } catch { return def; }
        }

        public static bool Bool(this Dictionary<string, object> d, string key, bool def = false)
        {
            if (d == null || !d.TryGetValue(key, out var v) || v == null) return def;
            if (v is bool b) return b;
            try { return Convert.ToDouble(v, CultureInfo.InvariantCulture) != 0; } catch { return def; }
        }

        public static object[] Arr(this Dictionary<string, object> d, string key)
            => d != null && d.TryGetValue(key, out var v) ? v as object[] ?? (v as System.Collections.ArrayList)?.ToArray() : null;
    }
}
