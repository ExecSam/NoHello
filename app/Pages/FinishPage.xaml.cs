using System;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Animation;
using NoHello.Core;

namespace NoHello.Pages
{
    public partial class FinishPage : PageBase
    {
        private bool _ok;

        public FinishPage()
        {
            InitializeComponent();
            SpinRot.BeginAnimation(RotateTransform.AngleProperty, new DoubleAnimation(0, 360, TimeSpan.FromSeconds(0.9)) { RepeatBehavior = RepeatBehavior.Forever });
        }

        public override async Task OnEnterAsync()
        {
            if (_ok) return;
            Working.Visibility = Visibility.Visible;
            Done.Visibility = Failed.Visibility = Visibility.Collapsed;
            PrimaryEnabled = false; PrimaryText = "Finish"; SecondaryText = null; BackVisible = false;
            Refresh();

            var started = DateTime.UtcNow;
            SystemWarn.Visibility = Visibility.Collapsed;
            WorkingTitle.Text = "Checking the sign-in screen can use your camera\u2026";
            WorkingBody.Text = "Windows signs you in as SYSTEM, so NoHello tests the camera under that account. This can take up to a minute.";
            var r = await CheckSystemCameraAsync();
            if (r == null)
            {
                WorkingTitle.Text = "Turning on face sign-in\u2026";
                WorkingBody.Text = "Adding the NoHello tile to the Windows sign-in screen.";
                r = await Backend.RunAsync(Cfg, "Enable");
            }
            var wait = TimeSpan.FromMilliseconds(900) - (DateTime.UtcNow - started);
            if (wait > TimeSpan.Zero) await Task.Delay(wait); // let the spinner read as a step, not a flicker

            if (r.Ok)
            {
                try
                {
                    Cfg.Enabled = true;
                    Cfg.OnboardingComplete = true;
                    Cfg.Save();
                }
                catch (Exception ex)
                {
                    Log.Error("saving onboarding state failed", ex);
                    r = new BackendResult { Ok = false, Message = "Couldn't save settings: " + ex.Message };
                }
            }

            Working.Visibility = Visibility.Collapsed;
            if (r.Ok)
            {
                _ok = true;
                Log.Info("onboarding complete");
                Done.Visibility = Visibility.Visible;
                var ease = new BackEase { EasingMode = EasingMode.EaseOut, Amplitude = 0.5 };
                DoneScale.BeginAnimation(ScaleTransform.ScaleXProperty, new DoubleAnimation(0.4, 1, TimeSpan.FromMilliseconds(420)) { EasingFunction = ease });
                DoneScale.BeginAnimation(ScaleTransform.ScaleYProperty, new DoubleAnimation(0.4, 1, TimeSpan.FromMilliseconds(420)) { EasingFunction = ease });
                PrimaryText = "Done"; PrimaryEnabled = true; SecondaryText = "Open settings";
            }
            else
            {
                Failed.Visibility = Visibility.Visible;
                FailText.Text = (string.IsNullOrEmpty(r.Message) ? "The NoHello backend couldn't register the sign-in tile." : r.Message) + " Details are in backend.log.";
                PrimaryText = "Try again"; PrimaryEnabled = true; BackVisible = true;
            }
            Refresh();
        }

        /// <summary>
        /// Runs the engine selftest as SYSTEM (the identity LogonUI uses). Returns a failed result if the camera definitely
        /// can't be opened there (the tile could never work), otherwise null and shows any inconclusive outcome as a warning.
        /// </summary>
        private async Task<BackendResult> CheckSystemCameraAsync()
        {
            var st = await Backend.RunAsync(Cfg, "SystemSelfTest");
            if (st.Ok) return null;
            var detail = st.Data?.ContainsKey("selftest") == true ? st.Data["selftest"] as System.Collections.Generic.Dictionary<string, object> : null;
            var code = detail == null ? (double?)null : detail.Num("exitCode", double.NaN);
            var msg = string.IsNullOrEmpty(st.Message) ? "The sign-in screen camera check failed." : st.Message;
            Log.Warn($"SYSTEM selftest failed (exit {code}): {msg}");
            if (code == 2)
                return new BackendResult { Ok = false, Message = "The sign-in screen can't open your camera, so face sign-in wouldn't work. " + msg };
            SystemWarn.Text = "Heads up: " + msg + " If face sign-in doesn't appear to work at the lock screen, check backend.log.";
            SystemWarn.Visibility = Visibility.Visible;
            return null;
        }

        public override async Task<bool> OnPrimaryAsync()
        {
            if (_ok) { Shell.Close(); return false; }
            await OnEnterAsync();
            return false;
        }

        public override async void OnSecondary()
        {
            if (_ok) await Shell.OpenSettingsAsync();
        }
    }
}
