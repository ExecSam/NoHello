using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Principal;
using System.Web.Script.Serialization;
using Microsoft.Win32;

namespace NoHello.Core
{
    /// <summary>
    /// Paths + persisted settings. Production: HKLM\SOFTWARE\NoHello. Dev (--dev-noreg): a JSON file in the dev data dir,
    /// so the whole UI can be exercised unelevated without touching the machine.
    /// </summary>
    internal sealed class AppConfig
    {
        public const string RegPath = @"SOFTWARE\NoHello";
        public const string DefaultDataDir = @"C:\ProgramData\NoHello";

        public bool Dev { get; private set; }
        public bool NoReg { get; private set; }
        public bool ForceOnboarding { get; private set; }
        public string DevPage { get; private set; }

        public string InstallDir { get; private set; }
        public string PythonExe { get; private set; }
        public string EnginePath { get; private set; }
        public string DataDir { get; private set; }
        public string BackendScript => Path.Combine(InstallDir, "backend", "NoHello.Backend.ps1");
        public string Uninstaller => Path.Combine(InstallDir, "unins000.exe");
        public string LogsDir => Path.Combine(DataDir, "logs");
        public string FacesDir => Path.Combine(DataDir, "faces");

        // persisted values
        public string Username { get; set; }
        public string Domain { get; set; }
        public string Sid { get; set; }
        public int CameraIndex { get; set; } = -1;
        public int TimeoutSec { get; set; } = 10;
        public bool Enabled { get; set; }
        public bool OnboardingComplete { get; set; }
        public bool DevSecretStored { get; set; }

        private string DevStore => Path.Combine(DataDir, "dev-registry.json");

        public static AppConfig FromArgs(string[] args)
        {
            var c = new AppConfig { InstallDir = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\') };
            string Next(ref int i) => i + 1 < args.Length ? args[++i] : null;
            for (var i = 0; i < args.Length; i++)
            {
                switch (args[i].ToLowerInvariant())
                {
                    case "--onboarding": c.ForceOnboarding = true; break;
                    case "--dev-python": c.PythonExe = Next(ref i); c.Dev = true; break;
                    case "--dev-engine": c.EnginePath = Next(ref i); c.Dev = true; break;
                    case "--dev-data": c.DataDir = Next(ref i); c.Dev = true; break;
                    case "--dev-noreg": c.NoReg = true; c.Dev = true; break;
                    case "--dev-page": c.DevPage = Next(ref i); c.Dev = true; break;
                }
            }
            c.Load();
            return c;
        }

        private void Load()
        {
            if (NoReg) LoadDev();
            else LoadRegistry();
            if (string.IsNullOrEmpty(DataDir)) DataDir = DefaultDataDir;
            if (string.IsNullOrEmpty(PythonExe)) PythonExe = Path.Combine(InstallDir, "python", "pythonw.exe");
            if (string.IsNullOrEmpty(EnginePath)) EnginePath = Path.Combine(InstallDir, "engine", "nohello_engine.py");
            if (string.IsNullOrEmpty(Username))
            {
                var (u, d) = Native.InteractiveUser();
                Username = u;
                Domain = d;
            }
            if (string.IsNullOrEmpty(Sid)) Sid = LookupSid(Username, Domain);
        }

        public static string LookupSid(string user, string domain)
        {
            try
            {
                var acct = string.IsNullOrEmpty(domain) || domain == "." ? new NTAccount(user) : new NTAccount(domain, user);
                return acct.Translate(typeof(SecurityIdentifier)).Value;
            }
            catch { return null; }
        }

        private void LoadRegistry()
        {
            try
            {
                using (var k = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64).OpenSubKey(RegPath))
                {
                    if (k == null) return;
                    // only adopt paths from the registry when not overridden on the command line
                    if (string.IsNullOrEmpty(PythonExe)) PythonExe = k.GetValue("PythonExe") as string;
                    if (string.IsNullOrEmpty(EnginePath)) EnginePath = k.GetValue("EnginePath") as string;
                    if (string.IsNullOrEmpty(DataDir)) DataDir = k.GetValue("DataDir") as string;
                    Username = k.GetValue("Username") as string;
                    Domain = k.GetValue("Domain") as string;
                    Sid = k.GetValue("Sid") as string;
                    CameraIndex = k.GetValue("CameraIndex") is int ci ? ci : -1;
                    TimeoutSec = k.GetValue("TimeoutSec") is int t && t > 0 ? t : 10;
                    Enabled = k.GetValue("Enabled") is int e && e == 1;
                    OnboardingComplete = k.GetValue("OnboardingComplete") is int o && o == 1;
                }
            }
            catch (Exception ex)
            {
                Log.Warn("registry read failed: " + ex.Message);
            }
        }

        private void LoadDev()
        {
            if (string.IsNullOrEmpty(DataDir)) DataDir = Path.Combine(Path.GetTempPath(), "NoHello-dev");
            try
            {
                if (!File.Exists(DevStore)) return;
                var d = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(DevStore));
                Username = d.Str("Username");
                Domain = d.Str("Domain");
                Sid = d.Str("Sid");
                CameraIndex = (int)d.Num("CameraIndex", -1);
                TimeoutSec = (int)d.Num("TimeoutSec", 10);
                Enabled = d.Bool("Enabled");
                OnboardingComplete = d.Bool("OnboardingComplete");
                DevSecretStored = d.Bool("DevSecretStored");
            }
            catch (Exception ex)
            {
                Log.Warn("dev store read failed: " + ex.Message);
            }
        }

        /// <summary>Persist the app-owned values (user/camera/timeout/onboarding). Enabled is owned by the backend.</summary>
        public void Save()
        {
            if (NoReg)
            {
                Directory.CreateDirectory(DataDir);
                var d = new Dictionary<string, object>
                {
                    ["Username"] = Username, ["Domain"] = Domain, ["Sid"] = Sid, ["CameraIndex"] = CameraIndex,
                    ["TimeoutSec"] = TimeoutSec, ["Enabled"] = Enabled, ["OnboardingComplete"] = OnboardingComplete,
                    ["DevSecretStored"] = DevSecretStored,
                };
                File.WriteAllText(DevStore, new JavaScriptSerializer().Serialize(d));
                Log.Info("dev: simulated registry write -> " + DevStore);
                return;
            }
            using (var k = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64).CreateSubKey(RegPath, true))
            {
                if (!string.IsNullOrEmpty(Username)) k.SetValue("Username", Username, RegistryValueKind.String);
                if (!string.IsNullOrEmpty(Domain)) k.SetValue("Domain", Domain, RegistryValueKind.String);
                if (!string.IsNullOrEmpty(Sid)) k.SetValue("Sid", Sid, RegistryValueKind.String);
                if (CameraIndex >= 0) k.SetValue("CameraIndex", CameraIndex, RegistryValueKind.DWord);
                k.SetValue("TimeoutSec", TimeoutSec, RegistryValueKind.DWord);
                k.SetValue("OnboardingComplete", OnboardingComplete ? 1 : 0, RegistryValueKind.DWord);
            }
        }

        public string FaceFile => Path.Combine(FacesDir, Username + ".npz");
        public DateTime? EnrolledAt => File.Exists(FaceFile) ? File.GetLastWriteTime(FaceFile) : (DateTime?)null;

        /// <summary>Last few verify results from engine.log, newest first.</summary>
        public List<ScanRecord> RecentScans(int max = 4)
        {
            var list = new List<ScanRecord>();
            try
            {
                var path = Path.Combine(LogsDir, "engine.log");
                if (!File.Exists(path)) return list;
                string[] lines;
                using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (var sr = new StreamReader(fs))
                    lines = sr.ReadToEnd().Split('\n');
                foreach (var raw in lines.Reverse())
                {
                    var l = raw.Trim();
                    var at = l.IndexOf("verify user=", StringComparison.Ordinal);
                    if (at < 0) continue;
                    var r = ScanRecord.Parse(l, at);
                    if (r != null) list.Add(r);
                    if (list.Count >= max) break;
                }
            }
            catch (Exception ex)
            {
                Log.Warn("reading engine.log failed: " + ex.Message);
            }
            return list;
        }
    }

    internal sealed class ScanRecord
    {
        public string When { get; set; }
        public string Result { get; set; }
        public double Score { get; set; }
        public double Live { get; set; }
        public int Ms { get; set; }

        public static ScanRecord Parse(string line, int at)
        {
            var kv = line.Substring(at).Split(' ').Select(p => p.Split('=')).Where(p => p.Length == 2)
                .GroupBy(p => p[0]).ToDictionary(g => g.Key, g => g.First()[1]);
            if (!kv.TryGetValue("result", out var res)) return null;
            double D(string k) => kv.TryGetValue(k, out var v) && double.TryParse(v, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out var x) ? x : 0;
            return new ScanRecord
            {
                When = at >= 19 ? line.Substring(0, 19) : "",
                Result = res,
                Score = D("score"),
                Live = D("live"),
                Ms = (int)D("total_ms"),
            };
        }
    }
}
