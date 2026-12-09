using System;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using NoHello.Core;

namespace NoHello.Pages
{
    public partial class SettingsPage : PageBase
    {
        private bool _suppressToggle;
        private bool _loading = true; // the slider fires ValueChanged while XAML applies Minimum; ignore until Load() has run

        public SettingsPage()
        {
            InitializeComponent();
            PrimaryVisible = false;
            BackVisible = false;
        }

        public override Task OnEnterAsync()
        {
            Load();
            return Task.CompletedTask;
        }

        private void Load()
        {
            _loading = true;
            SetToggle(Cfg.Enabled);
            UpdateHero();
            AccountVal.Text = $"{Cfg.Domain}\\{Cfg.Username}";
            CameraVal.Text = Cfg.CameraIndex >= 0 ? "Camera " + (Cfg.CameraIndex + 1) : "Not chosen";
            var enrolled = Cfg.EnrolledAt;
            FaceVal.Text = enrolled.HasValue ? "Saved " + enrolled.Value.ToString("d MMM yyyy, HH:mm") : "Not saved yet";
            FaceVal.Foreground = (Brush)FindResource(enrolled.HasValue ? "TextBrush" : "WarnBrush");
            var pw = Cfg.NoReg ? Cfg.DevSecretStored : Native.SecretExists();
            PasswordVal.Text = pw ? "Saved securely by Windows" : "Not saved";
            PasswordVal.Foreground = (Brush)FindResource(pw ? "TextBrush" : "WarnBrush");
            Timeout.Value = Math.Max(5, Math.Min(30, Cfg.TimeoutSec));
            TimeoutVal.Text = $"{Timeout.Value:0} s";
            LoadScans();
            _loading = false;
        }

        private void UpdateHero()
        {
            var on = Cfg.Enabled;
            HeroTitle.Text = on ? "Face sign-in is on" : "Face sign-in is off";
            HeroSub.Text = on
                ? $"The NoHello tile appears on the lock screen for {Cfg.Username}."
                : "The lock screen only offers your password and PIN.";
        }

        private void LoadScans()
        {
            Scans.Children.Clear();
            var scans = Cfg.RecentScans(5);
            if (scans.Count == 0)
            {
                Scans.Children.Add(new TextBlock { Style = (Style)FindResource("Small"), Text = "No sign-in attempts yet. Lock your PC (Win + L) to try one." });
                return;
            }
            foreach (var s in scans)
            {
                var ok = s.Result == "match";
                var g = new Grid { Height = 34 };
                g.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(28) });
                g.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(150) });
                g.ColumnDefinitions.Add(new ColumnDefinition());
                g.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
                g.Children.Add(new Ellipse(ok ? "OkBrush" : s.Result == "nomatch" ? "WarnBrush" : "FaintBrush", this));
                var what = ok ? "Recognised" : s.Result == "nomatch" ? "Not recognised" : s.Result == "timeout" ? "Timed out" : s.Result == "nocamera" ? "No camera" : s.Result;
                var t1 = new TextBlock { Text = what, FontSize = 13.5, Foreground = (Brush)FindResource("TextBrush"), VerticalAlignment = VerticalAlignment.Center };
                Grid.SetColumn(t1, 1);
                var t2 = new TextBlock { Text = FormatWhen(s.When), Style = (Style)FindResource("Small"), VerticalAlignment = VerticalAlignment.Center };
                Grid.SetColumn(t2, 2);
                var t3 = new TextBlock { Text = s.Score > 0 ? $"match {s.Score:0.00}  live {s.Live:0.00}" : "", Style = (Style)FindResource("Small"), Foreground = (Brush)FindResource("FaintBrush"), VerticalAlignment = VerticalAlignment.Center };
                Grid.SetColumn(t3, 3);
                g.Children.Add(t1); g.Children.Add(t2); g.Children.Add(t3);
                Scans.Children.Add(g);
            }
        }

        private static string FormatWhen(string raw)
        {
            if (!DateTime.TryParse(raw, out var t)) return raw;
            if (t.Date == DateTime.Today) return "Today " + t.ToString("HH:mm");
            if (t.Date == DateTime.Today.AddDays(-1)) return "Yesterday " + t.ToString("HH:mm");
            return t.ToString("d MMM, HH:mm");
        }

        private void SetToggle(bool on)
        {
            _suppressToggle = true;
            EnabledToggle.IsChecked = on;
            _suppressToggle = false;
        }

        // Checked/Unchecked (not Click) so UI Automation's toggle pattern goes through the same path as a mouse click.
        private async void Enabled_Changed(object sender, RoutedEventArgs e)
        {
            if (_suppressToggle || _loading) return;
            var want = EnabledToggle.IsChecked == true;
            if (want == Cfg.Enabled) return;
            if (want && !Cfg.EnrolledAt.HasValue)
            {
                SetToggle(false);
                Shell.ShowError("Scan your face first", "There's no saved face scan for " + Cfg.Username + " yet. Choose “Scan my face again”, then turn face sign-in on.");
                return;
            }
            EnabledToggle.IsEnabled = false;
            ToggleBusy.Visibility = Visibility.Visible;
            var r = await Backend.RunAsync(Cfg, want ? "Enable" : "Disable");
            ToggleBusy.Visibility = Visibility.Collapsed;
            EnabledToggle.IsEnabled = true;
            if (r.Ok)
            {
                Cfg.Enabled = want;
                if (Cfg.NoReg) Cfg.Save();
            }
            else
            {
                SetToggle(!want);
                Shell.ShowError(want ? "Couldn't turn face sign-in on" : "Couldn't turn face sign-in off", r.Message + " Details are in backend.log.");
            }
            UpdateHero();
        }

        private void Timeout_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
        {
            if (TimeoutVal == null) return;
            TimeoutVal.Text = $"{e.NewValue:0} s";
            if (_loading) return;
            Cfg.TimeoutSec = (int)Math.Round(e.NewValue);
            try { Cfg.Save(); }
            catch (Exception ex) { Log.Error("saving timeout failed", ex); }
        }

        private async void Test_Click(object sender, RoutedEventArgs e) => await Shell.OpenFromSettings(new TestPage());
        private async void Reenrol_Click(object sender, RoutedEventArgs e) => await Shell.OpenFromSettings(new EnrollPage());
        private async void Password_Click(object sender, RoutedEventArgs e) => await Shell.OpenFromSettings(new AccountPage());
        private async void Camera_Click(object sender, RoutedEventArgs e) => await Shell.OpenFromSettings(new CameraPage());

        private void Logs_Click(object sender, RoutedEventArgs e)
        {
            try
            {
                Directory.CreateDirectory(Cfg.LogsDir);
                Process.Start(new ProcessStartInfo("explorer.exe", EngineSession.Quote(Cfg.LogsDir)) { UseShellExecute = true });
            }
            catch (Exception ex)
            {
                Shell.ShowError("Couldn't open the logs folder", ex.Message);
            }
        }

        private async void Uninstall_Click(object sender, RoutedEventArgs e)
        {
            var go = await Shell.Confirm("Uninstall NoHello?",
                "This removes the face sign-in tile, your saved face scan and the stored password, then removes the app. Your Windows password and PIN aren't affected.",
                "Uninstall", "Keep NoHello", danger: true);
            if (!go) return;
            if (Cfg.Dev)
            {
                Log.Info("dev: uninstall simulated");
                Shell.ShowError("Developer mode", "Uninstall is not run in developer mode.");
                return;
            }
            if (!File.Exists(Cfg.Uninstaller))
            {
                Shell.ShowError("Uninstaller not found", "Use Settings > Apps > Installed apps to remove NoHello.");
                return;
            }
            try
            {
                Process.Start(new ProcessStartInfo(Cfg.Uninstaller) { UseShellExecute = true });
                Shell.Close();
            }
            catch (Exception ex)
            {
                Shell.ShowError("Couldn't start the uninstaller", ex.Message);
            }
        }

        /// <summary>Tiny status dot.</summary>
        private sealed class Ellipse : Border
        {
            public Ellipse(string brushKey, FrameworkElement owner)
            {
                Width = Height = 8;
                CornerRadius = new CornerRadius(4);
                Background = (Brush)owner.FindResource(brushKey);
                HorizontalAlignment = HorizontalAlignment.Left;
                VerticalAlignment = VerticalAlignment.Center;
            }
        }
    }
}
