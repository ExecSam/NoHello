using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;

namespace NoHello.Core
{
    internal sealed class BackendResult
    {
        public bool Ok;
        public string Message;
        public System.Collections.Generic.Dictionary<string, object> Data;
    }

    /// <summary>Runs backend\NoHello.Backend.ps1 -Action X (the app is already elevated). Last stdout JSON line is the result.</summary>
    internal static class Backend
    {
        public static Task<BackendResult> RunAsync(AppConfig cfg, string action) => Task.Run(() => Run(cfg, action));

        private static BackendResult Run(AppConfig cfg, string action)
        {
            if (cfg.NoReg)
            {
                Log.Info("dev: simulated backend -Action " + action);
                System.Threading.Thread.Sleep(600);
                return new BackendResult { Ok = true, Message = "simulated" };
            }
            if (!File.Exists(cfg.BackendScript))
                return new BackendResult { Ok = false, Message = "The NoHello backend script is missing. Reinstall NoHello to repair it." };
            try
            {
                var ps = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), @"WindowsPowerShell\v1.0\powershell.exe");
                var psi = new ProcessStartInfo(ps, $"-NoProfile -NonInteractive -ExecutionPolicy Bypass -File {EngineSession.Quote(cfg.BackendScript)} -Action {action}")
                {
                    UseShellExecute = false, CreateNoWindow = true,
                    RedirectStandardOutput = true, RedirectStandardError = true,
                    StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
                };
                using (var p = Process.Start(psi))
                {
                    var errTask = p.StandardError.ReadToEndAsync();
                    var output = p.StandardOutput.ReadToEnd();
                    if (!p.WaitForExit(120000)) { try { p.Kill(); } catch { } }
                    var err = errTask.Result;
                    if (!string.IsNullOrWhiteSpace(err)) Log.Warn("backend " + action + " stderr: " + err.Trim());
                    var last = output.Split('\n').Select(l => l.Trim()).LastOrDefault(l => l.StartsWith("{", StringComparison.Ordinal));
                    var d = Json.Parse(last);
                    var ok = p.ExitCode == 0 && (d == null || d.Bool("ok", true));
                    var msg = d.Str("message") ?? d.Str("error");
                    Log.Info($"backend {action}: exit={p.ExitCode} ok={ok} {msg}");
                    return new BackendResult { Ok = ok, Message = msg ?? (ok ? "" : "The backend reported an error (exit " + p.ExitCode + ")."), Data = d };
                }
            }
            catch (Exception ex)
            {
                Log.Error("backend " + action + " failed", ex);
                return new BackendResult { Ok = false, Message = "Could not run the NoHello backend: " + ex.Message };
            }
        }
    }
}
