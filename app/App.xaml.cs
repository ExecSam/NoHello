using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Windows;
using System.Windows.Threading;
using NoHello.Core;

namespace NoHello
{
    public partial class App : Application
    {
        internal static AppConfig Config { get; private set; }

        [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr h);
        [DllImport("user32.dll")] private static extern bool ShowWindow(IntPtr h, int cmd);

        protected override void OnStartup(StartupEventArgs e)
        {
            base.OnStartup(e);
            Config = AppConfig.FromArgs(e.Args);

            if (Config.Dev && IsAdmin())
            {
                // --dev-* flags redirect the Python/engine/data paths and skip wizard steps. An elevated process must never
                // honour them (a tampered shortcut + "Run as administrator" would run attacker code as admin).
                // Checked before Log.Init so --dev-data cannot even choose where an elevated process writes its log.
                MessageBox.Show("NoHello's developer options (--dev-*) can't be used when running as administrator.\n\nStart NoHello normally from the Start menu.",
                    "NoHello", MessageBoxButton.OK, MessageBoxImage.Warning);
                Shutdown(1);
                return;
            }

            Log.Init(Config.DataDir);
            Log.Info($"start v{typeof(App).Assembly.GetName().Version} args=[{string.Join(" ", e.Args)}] dev={Config.Dev} admin={IsAdmin()}");

            if (!Config.Dev && !IsAdmin())
            {
                // asInvoker manifest + self-elevation keeps --dev runs possible without admin.
                try
                {
                    var exe = Process.GetCurrentProcess().MainModule.FileName;
                    Process.Start(new ProcessStartInfo(exe, string.Join(" ", e.Args.Select(EngineSession.Quote))) { UseShellExecute = true, Verb = "runas" });
                }
                catch (Win32Exception ex) when (ex.NativeErrorCode == 1223)
                {
                    Log.Info("elevation cancelled by user");
                }
                catch (Exception ex)
                {
                    Log.Error("elevation failed", ex);
                    MessageBox.Show("NoHello needs administrator rights to set up face sign-in.\n\n" + ex.Message, "NoHello", MessageBoxButton.OK, MessageBoxImage.Warning);
                }
                Shutdown(0);
                return;
            }

            if (ActivateExisting())
            {
                Shutdown(0);
                return;
            }

            DispatcherUnhandledException += OnUnhandled;
            AppDomain.CurrentDomain.UnhandledException += (_, a) => Log.Error("unhandled (domain)", a.ExceptionObject as Exception);

            var wizard = Config.ForceOnboarding || !Config.OnboardingComplete;
            var w = new MainWindow(Config, wizard);
            MainWindow = w;
            w.Show();
        }

        private static bool ActivateExisting()
        {
            try
            {
                var me = Process.GetCurrentProcess();
                foreach (var p in Process.GetProcessesByName(me.ProcessName))
                {
                    if (p.Id == me.Id || p.SessionId != me.SessionId || p.MainWindowHandle == IntPtr.Zero) continue;
                    ShowWindow(p.MainWindowHandle, 9);
                    SetForegroundWindow(p.MainWindowHandle);
                    Log.Info("another instance is running; activated it");
                    return true;
                }
            }
            catch { }
            return false;
        }

        private void OnUnhandled(object sender, DispatcherUnhandledExceptionEventArgs e)
        {
            Log.Error("unhandled", e.Exception);
            e.Handled = true;
            (MainWindow as MainWindow)?.ShowError("Something went wrong", "NoHello hit an unexpected problem: " + e.Exception.Message + "\n\nDetails were written to app.log.");
        }

        protected override void OnExit(ExitEventArgs e)
        {
            Engines.KillAll();
            Log.Info("exit");
            base.OnExit(e);
        }

        internal static bool IsAdmin()
        {
            using (var id = WindowsIdentity.GetCurrent())
                return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
        }
    }
}
