using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace NoHello.Core
{
    /// <summary>Decoded engine message: the JSON object plus (for frames) a frozen bitmap ready for the UI.</summary>
    internal sealed class EngineMessage
    {
        public string Type;
        public Dictionary<string, object> Data;
        public BitmapSource Frame;
    }

    /// <summary>
    /// One engine process speaking the JSON-lines streaming protocol (CONTRACT-v2). Messages are raised on the UI
    /// dispatcher. Frames are coalesced: if the UI falls behind, stale frames are dropped rather than queued.
    /// </summary>
    internal sealed class EngineSession : IDisposable
    {
        private readonly AppConfig _cfg;
        private readonly Dispatcher _ui;
        private Process _proc;
        private IntPtr _job;
        private int _disposed;
        private EngineMessage _pendingFrame;
        private int _framePosted;

        public event Action<EngineMessage> Message;
        /// <summary>Exit code (or -1 if it could not start / was killed). Raised once, on the UI thread.</summary>
        public event Action<int, string> Exited;

        public EngineSession(AppConfig cfg, Dispatcher ui)
        {
            _cfg = cfg;
            _ui = ui;
        }

        public static string Quote(string a) => a.IndexOfAny(new[] { ' ', '\t', '"' }) >= 0 ? "\"" + a.Replace("\"", "\\\"") + "\"" : a;

        public void Start(params string[] args)
        {
            var all = new List<string> { "-I", "-B", _cfg.EnginePath };
            all.AddRange(args);
            all.Add("--data-dir");
            all.Add(_cfg.DataDir);
            var psi = new ProcessStartInfo(_cfg.PythonExe, string.Join(" ", all.Select(Quote)))
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardInput = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = new UTF8Encoding(false),
                StandardErrorEncoding = new UTF8Encoding(false),
                WorkingDirectory = Path.GetDirectoryName(_cfg.EnginePath) ?? _cfg.InstallDir,
            };
            // isolated mode already ignores PYTHON* vars; scrub them anyway so behaviour matches the CP
            foreach (var k in psi.EnvironmentVariables.Keys.Cast<string>().Where(k => k.StartsWith("PYTHON", StringComparison.OrdinalIgnoreCase)).ToList())
                psi.EnvironmentVariables.Remove(k);

            Log.Info("engine start: " + string.Join(" ", args));
            if (!File.Exists(_cfg.PythonExe) || !File.Exists(_cfg.EnginePath))
            {
                var missing = !File.Exists(_cfg.PythonExe) ? _cfg.PythonExe : _cfg.EnginePath;
                Log.Error("engine files missing: " + missing);
                RaiseExit(-1, "NoHello's face engine is missing (" + missing + "). Reinstall NoHello to repair it.");
                return;
            }
            try
            {
                _proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
                _proc.Start();
                _job = Native.CreateKillOnCloseJob();
                Native.AssignToJob(_job, _proc.Handle);
            }
            catch (Exception ex)
            {
                Log.Error("engine failed to start", ex);
                RaiseExit(-1, "The face engine could not be started: " + ex.Message);
                return;
            }
            var proc = _proc;
            Task.Run(() => ReadStdout(proc));
            Task.Run(() => DrainStderr(proc));
        }

        private void ReadStdout(Process proc)
        {
            string lastError = null;
            try
            {
                string line;
                var reader = proc.StandardOutput;
                while ((line = reader.ReadLine()) != null)
                {
                    if (Volatile.Read(ref _disposed) != 0) break;
                    var d = Json.Parse(line);
                    if (d == null) { Log.Warn("engine: non-JSON stdout line ignored (" + Math.Min(line.Length, 200) + " chars)"); continue; }
                    var msg = new EngineMessage { Type = d.Str("type") ?? (d.ContainsKey("result") ? "result" : "unknown"), Data = d };
                    if (msg.Type == "error") lastError = d.Str("message");
                    if (msg.Type == "frame")
                    {
                        msg.Frame = DecodeJpeg(d.Str("jpeg"));
                        d.Remove("jpeg");
                        // coalesce: keep only the newest frame pending for the UI
                        Interlocked.Exchange(ref _pendingFrame, msg);
                        if (Interlocked.CompareExchange(ref _framePosted, 1, 0) == 0)
                            _ui.BeginInvoke(DispatcherPriority.Render, new Action(FlushFrame));
                    }
                    else
                    {
                        if (d.TryGetValue("cameras", out var cams) && cams is object[] arr)
                            foreach (var c in arr.OfType<Dictionary<string, object>>())
                                if (c.Str("thumb") is string t) { c["thumbImage"] = DecodeJpeg(t); c.Remove("thumb"); }
                        _ui.BeginInvoke(new Action(() => { if (Volatile.Read(ref _disposed) == 0) Message?.Invoke(msg); }));
                    }
                }
            }
            catch (Exception ex)
            {
                if (Volatile.Read(ref _disposed) == 0) Log.Warn("engine stdout reader stopped: " + ex.Message);
            }
            var code = -1;
            try { proc.WaitForExit(3000); code = proc.HasExited ? proc.ExitCode : -1; } catch { }
            Log.Info("engine exit code " + code + (lastError != null ? " error=" + lastError : ""));
            RaiseExit(code, lastError);
        }

        private void FlushFrame()
        {
            Interlocked.Exchange(ref _framePosted, 0);
            var m = Interlocked.Exchange(ref _pendingFrame, null);
            if (m != null && Volatile.Read(ref _disposed) == 0) Message?.Invoke(m);
        }

        private static void DrainStderr(Process proc)
        {
            try
            {
                string line;
                var n = 0;
                while ((line = proc.StandardError.ReadLine()) != null)
                    if (n++ < 50 && line.Trim().Length > 0) Log.Warn("engine stderr: " + line);
            }
            catch { }
        }

        private static BitmapSource DecodeJpeg(string b64)
        {
            if (string.IsNullOrEmpty(b64)) return null;
            try
            {
                var bytes = Convert.FromBase64String(b64);
                var bmp = new BitmapImage();
                bmp.BeginInit();
                bmp.CacheOption = BitmapCacheOption.OnLoad;
                bmp.StreamSource = new MemoryStream(bytes);
                bmp.EndInit();
                bmp.Freeze(); // frozen => safe to hand to the UI thread
                return bmp;
            }
            catch
            {
                return null;
            }
        }

        private void RaiseExit(int code, string error)
        {
            _ui.BeginInvoke(new Action(() => { if (Volatile.Read(ref _disposed) == 0) Exited?.Invoke(code, error); }));
        }

        /// <summary>Asks the stream to stop (quit on stdin); the process tree is killed if it has not exited shortly after.</summary>
        public Task Stopped { get; private set; } = Task.CompletedTask;

        public void Dispose()
        {
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            var proc = _proc;
            var job = _job;
            _proc = null;
            _job = IntPtr.Zero;
            if (proc == null) return;
            Stopped = Task.Run(() =>
            {
                try
                {
                    if (!proc.HasExited)
                    {
                        try { proc.StandardInput.WriteLine("quit"); proc.StandardInput.Flush(); proc.StandardInput.Close(); } catch { }
                        if (!proc.WaitForExit(1500)) KillTree(proc);
                    }
                }
                catch { }
                finally
                {
                    Native.KillJob(job);
                    if (job != IntPtr.Zero) Native.CloseHandle(job);
                    proc.Dispose();
                }
            });
        }

        /// <summary>Synchronous hard stop for app shutdown.</summary>
        public void Kill()
        {
            var proc = _proc;
            var job = _job;
            Interlocked.Exchange(ref _disposed, 1);
            _proc = null;
            _job = IntPtr.Zero;
            try { if (proc != null && !proc.HasExited) KillTree(proc); } catch { }
            Native.KillJob(job);
            if (job != IntPtr.Zero) Native.CloseHandle(job);
        }

        private static void KillTree(Process proc)
        {
            try
            {
                var tk = Process.Start(new ProcessStartInfo("taskkill.exe", "/T /F /PID " + proc.Id) { CreateNoWindow = true, UseShellExecute = false });
                tk?.WaitForExit(3000);
            }
            catch { }
            try { if (!proc.HasExited) proc.Kill(); } catch { }
        }
    }

    /// <summary>Tracks live sessions so app shutdown can kill every engine process.</summary>
    internal static class Engines
    {
        private static readonly List<EngineSession> Live = new List<EngineSession>();
        public static EngineSession Start(AppConfig cfg, Dispatcher ui, Action<EngineMessage> onMsg, Action<int, string> onExit, params string[] args)
        {
            var s = new EngineSession(cfg, ui);
            s.Message += onMsg;
            s.Exited += (c, e) => { lock (Live) Live.Remove(s); onExit?.Invoke(c, e); };
            lock (Live) Live.Add(s);
            s.Start(args);
            return s;
        }

        /// <summary>Stops the session; the returned task completes once the process (and the camera) is released.</summary>
        public static Task Stop(ref EngineSession s)
        {
            var x = s;
            s = null;
            if (x == null) return Task.CompletedTask;
            lock (Live) Live.Remove(x);
            x.Dispose();
            return x.Stopped;
        }

        public static void KillAll()
        {
            EngineSession[] all;
            lock (Live) { all = Live.ToArray(); Live.Clear(); }
            foreach (var s in all) s.Kill();
        }
    }
}
