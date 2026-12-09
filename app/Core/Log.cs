using System;
using System.IO;
using System.Text;

namespace NoHello.Core
{
    /// <summary>Append-only app log (logs\app.log). Never pass secrets in here.</summary>
    internal static class Log
    {
        private static readonly object Gate = new object();
        private const long MaxBytes = 1024 * 1024;
        public static string FilePath { get; private set; }

        public static void Init(string dataDir)
        {
            try
            {
                var dir = Path.Combine(dataDir, "logs");
                Directory.CreateDirectory(dir);
                FilePath = Path.Combine(dir, "app.log");
            }
            catch
            {
                FilePath = Path.Combine(Path.GetTempPath(), "NoHello-app.log");
            }
        }

        public static void Info(string msg) => Write("INFO", msg);
        public static void Warn(string msg) => Write("WARN", msg);
        public static void Error(string msg, Exception ex = null) => Write("ERROR", ex == null ? msg : msg + " | " + ex);

        private static void Write(string level, string msg)
        {
            if (FilePath == null) return;
            try
            {
                lock (Gate)
                {
                    var fi = new FileInfo(FilePath);
                    if (fi.Exists && fi.Length > MaxBytes)
                    {
                        var old = FilePath + ".1";
                        if (File.Exists(old)) File.Delete(old);
                        File.Move(FilePath, old);
                    }
                    File.AppendAllText(FilePath,
                        $"{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff} [{level}] {msg}{Environment.NewLine}", Encoding.UTF8);
                }
            }
            catch
            {
                // logging must never take the app down
            }
        }
    }
}
