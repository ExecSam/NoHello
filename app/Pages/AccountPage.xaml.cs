using System;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using NoHello.Core;

namespace NoHello.Pages
{
    public partial class AccountPage : PageBase
    {
        private bool _hasSaved;

        public AccountPage()
        {
            InitializeComponent();
            PrimaryText = "Check and save";
            PrimaryEnabled = false;
        }

        public override Task OnEnterAsync()
        {
            UserName.Text = Cfg.Username;
            UserDetail.Text = $"{Cfg.Domain}\\{Cfg.Username}, signed in to this desktop";
            Initial.Text = string.IsNullOrEmpty(Cfg.Username) ? "?" : Cfg.Username.Substring(0, 1).ToUpperInvariant();
            _hasSaved = Cfg.NoReg ? Cfg.DevSecretStored : Native.SecretExists();
            SecondaryText = _hasSaved && !Standalone ? "Keep saved password" : null;
            PrimaryText = Standalone ? "Update password" : "Check and save";
            Status.Visibility = Visibility.Collapsed;
            Pw.Clear();
            UpdateCaps();
            Refresh();
            Dispatcher.BeginInvoke(new Action(() => Pw.Focus()), System.Windows.Threading.DispatcherPriority.Input);
            return Task.CompletedTask;
        }

        public override Task OnLeaveAsync()
        {
            Pw.Clear();
            return Task.CompletedTask;
        }

        public override async void OnSecondary()
        {
            if (_hasSaved) await Shell.Next();
        }

        private void Pw_Changed(object sender, RoutedEventArgs e)
        {
            PrimaryEnabled = Pw.SecurePassword.Length > 0;
            if (Status.Visibility == Visibility.Visible && Pw.SecurePassword.Length > 0) Status.Visibility = Visibility.Collapsed;
            Refresh();
        }

        private void Pw_KeyDown(object sender, KeyEventArgs e) => UpdateCaps();
        private void UpdateCaps() => CapsHint.Visibility = Keyboard.IsKeyToggled(Key.CapsLock) ? Visibility.Visible : Visibility.Collapsed;

        public override async Task<bool> OnPrimaryAsync()
        {
            var user = Cfg.Username;
            var domain = Cfg.Domain;
            Pw.IsEnabled = false;
            PrimaryText = "Checking…";
            PrimaryEnabled = false;
            Refresh();
            int err;
            // SecurePassword returns a copy; it is disposed (and zeroed) when we are done with it.
            using (var secure = Pw.SecurePassword)
            {
                secure.MakeReadOnly();
                err = await Task.Run(() => Native.ValidatePassword(user, domain, secure));
                if (err == 0)
                {
                    try
                    {
                        if (Cfg.NoReg)
                        {
                            Log.Info("dev: password validated; LSA store simulated");
                            Cfg.DevSecretStored = true;
                        }
                        else
                        {
                            await Task.Run(() => Native.StoreSecret(secure));
                            Log.Info("password validated and stored in LSA for " + domain + "\\" + user);
                        }
                        Cfg.Sid = AppConfig.LookupSid(user, domain) ?? Cfg.Sid;
                        Cfg.Save();
                    }
                    catch (Exception ex)
                    {
                        Log.Error("storing password failed", ex);
                        err = -2;
                        ShowStatus(false, "The password is correct, but Windows refused to store it (" + ex.Message + ").");
                    }
                }
            }
            Pw.Clear();
            Pw.IsEnabled = true;
            PrimaryText = Standalone ? "Update password" : "Check and save";

            if (err == 0)
            {
                ShowStatus(true, "Password checked and saved.");
                Refresh();
                await Task.Delay(650);
                return true;
            }
            if (err > 0)
            {
                Log.Warn("password validation failed, win32 error " + err);
                ShowStatus(false, Describe(err));
            }
            Refresh();
            Pw.Focus();
            return false;
        }

        private static string Describe(int err)
        {
            switch (err)
            {
                case 1326: return "That password isn't right. Check Caps Lock and the keyboard layout, then try again.";
                case 1327: return "Windows won't accept this account for sign-in right now (an account restriction applies, for example a blank password).";
                case 1328: return "This account isn't allowed to sign in at this time of day.";
                case 1330: return "The password has expired. Change it in Windows first, then come back.";
                case 1331: return "This account is disabled.";
                case 1909: return "This account is locked out after too many wrong passwords. Wait a while, then try again.";
                case 1385: return "This account isn't allowed to sign in interactively on this PC.";
                default: return "Windows couldn't check the password (error " + err + ").";
            }
        }

        private void ShowStatus(bool ok, string text)
        {
            Status.Visibility = Visibility.Visible;
            Status.Background = new SolidColorBrush(ok ? Color.FromArgb(0x1F, 0x3B, 0xE3, 0xB0) : Color.FromArgb(0x1F, 0xFF, 0x5C, 0x7A));
            StatusIcon.Text = ok ? "" : "";
            StatusIcon.Foreground = (Brush)FindResource(ok ? "OkBrush" : "ErrBrush");
            StatusText.Text = text;
        }
    }
}
