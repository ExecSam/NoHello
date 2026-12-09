using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Shapes;
using NoHello.Core;
using NoHello.Pages;

namespace NoHello
{
    public partial class MainWindow : Window
    {
        private readonly AppConfig _cfg;
        private readonly bool _wizard;
        private readonly List<PageBase> _pages = new List<PageBase>();
        private readonly string[] _stepNames = { "Welcome", "Camera", "Password", "Your face", "Test", "Finish" };
        private int _index = -1;
        private PageBase _current;
        private SettingsPage _settings;
        private bool _navigating;
        private TaskCompletionSource<bool> _dialog;

        internal MainWindow(AppConfig cfg, bool wizard)
        {
            _cfg = cfg;
            _wizard = wizard;
            InitializeComponent();
            DevBadge.Visibility = cfg.Dev ? Visibility.Visible : Visibility.Collapsed;
            SourceInitialized += (_, __) => StyleFrame();
            Loaded += async (_, __) => await StartAsync();
            Closing += (_, __) => { Engines.KillAll(); };
            PreviewKeyDown += (s, e) =>
            {
                if (e.Key == System.Windows.Input.Key.Escape && DialogLayer.Visibility == Visibility.Visible) { CloseDialog(false); e.Handled = true; }
            };
        }

        private async Task StartAsync()
        {
            if (_wizard)
            {
                _pages.AddRange(new PageBase[] { new WelcomePage(), new CameraPage(), new AccountPage(), new EnrollPage(), new TestPage(), new FinishPage() });
                BuildRail();
                var start = 0;
                if (_cfg.DevPage != null)
                {
                    var i = Array.FindIndex(_stepNames, n => n.Replace(" ", "").Equals(_cfg.DevPage, StringComparison.OrdinalIgnoreCase));
                    if (i < 0) i = _pages.FindIndex(p => p.GetType().Name.StartsWith(_cfg.DevPage, StringComparison.OrdinalIgnoreCase));
                    if (i >= 0) start = i;
                }
                await GoToIndex(start, true);
            }
            else
            {
                await OpenSettingsAsync();
            }
        }

        // ------------------------------------------------------------------ navigation
        internal async Task GoToIndex(int i, bool forward)
        {
            if (i < 0 || i >= _pages.Count) return;
            _index = i;
            UpdateRail();
            await Show(_pages[i], forward);
        }

        internal Task GoTo<T>() where T : PageBase
        {
            var i = _pages.FindIndex(p => p is T);
            return i >= 0 ? GoToIndex(i, i > _index) : Task.CompletedTask;
        }

        internal Task Next() => GoToIndex(_index + 1, true);

        internal async Task OpenSettingsAsync()
        {
            ModeText.Text = "Settings";
            RailColumn.Width = new GridLength(0);
            Rail.Visibility = Visibility.Collapsed;
            _pages.Clear();
            _index = -1;
            _settings = _settings ?? new SettingsPage();
            await Show(_settings, false);
        }

        internal async Task OpenFromSettings(PageBase page)
        {
            page.Standalone = true;
            await Show(page, true);
        }

        private async Task Show(PageBase page, bool forward)
        {
            if (_navigating) return;
            _navigating = true;
            try
            {
                var old = _current;
                if (old != null)
                {
                    try { await old.OnLeaveAsync(); } catch (Exception ex) { Log.Error("OnLeave failed", ex); }
                    await Animate(0, forward ? -28 : 28, 130, false);
                }
                page.Shell = this;
                _current = page;
                Host.Content = page;
                RefreshFooter(page);
                var enter = Animate(1, 0, 280, true, forward ? 34 : -34);
                try { await page.OnEnterAsync(); } catch (Exception ex) { Log.Error("OnEnter failed", ex); ShowError("Something went wrong", ex.Message); }
                await enter;
            }
            finally
            {
                _navigating = false;
            }
        }

        private Task Animate(double opacity, double x, int ms, bool easeOut, double? fromX = null)
        {
            var tcs = new TaskCompletionSource<bool>();
            var ease = new CubicEase { EasingMode = easeOut ? EasingMode.EaseOut : EasingMode.EaseIn };
            var dur = TimeSpan.FromMilliseconds(ms);
            var op = new DoubleAnimation(opacity, dur) { EasingFunction = ease };
            op.Completed += (_, __) => tcs.TrySetResult(true);
            var tx = fromX.HasValue ? new DoubleAnimation(fromX.Value, x, dur) { EasingFunction = ease } : new DoubleAnimation(x, dur) { EasingFunction = ease };
            Host.BeginAnimation(OpacityProperty, op);
            HostX.BeginAnimation(TranslateTransform.XProperty, tx);
            return tcs.Task;
        }

        internal void RefreshFooter(PageBase p)
        {
            if (p != _current) return;
            PrimaryButton.Content = p.PrimaryText;
            PrimaryButton.IsEnabled = p.PrimaryEnabled;
            PrimaryButton.Visibility = p.PrimaryVisible ? Visibility.Visible : Visibility.Collapsed;
            SecondaryButton.Content = p.SecondaryText;
            SecondaryButton.Visibility = string.IsNullOrEmpty(p.SecondaryText) ? Visibility.Collapsed : Visibility.Visible;
            var back = p.Standalone || (_wizard && _index > 0 && p.BackVisible);
            BackButton.Visibility = back ? Visibility.Visible : Visibility.Hidden;
            BackText.Text = p.Standalone ? "Settings" : "Back";
            Footer.Visibility = p is SettingsPage ? Visibility.Collapsed : Visibility.Visible;
        }

        private async void Primary_Click(object sender, RoutedEventArgs e)
        {
            var p = _current;
            if (p == null || _navigating) return;
            PrimaryButton.IsEnabled = false;
            bool advance;
            try { advance = await p.OnPrimaryAsync(); }
            catch (Exception ex) { Log.Error("primary action failed", ex); ShowError("Something went wrong", ex.Message); advance = false; }
            if (p != _current) return;
            RefreshFooter(p);
            if (!advance) return;
            if (p.Standalone) await ShowSettingsHome();
            else if (_wizard && _index < _pages.Count - 1) await Next();
        }

        private void Secondary_Click(object sender, RoutedEventArgs e) => _current?.OnSecondary();

        private async void Back_Click(object sender, RoutedEventArgs e)
        {
            if (_current == null || _navigating) return;
            if (_current.Standalone) await ShowSettingsHome();
            else if (_index > 0) await GoToIndex(_index - 1, false);
        }

        internal async Task ShowSettingsHome()
        {
            if (_settings == null) { await OpenSettingsAsync(); return; }
            await Show(_settings, false);
        }

        // ------------------------------------------------------------------ rail
        private readonly List<(Border dot, TextBlock num, TextBlock label, Border line)> _rail = new List<(Border, TextBlock, TextBlock, Border)>();

        private void BuildRail()
        {
            Steps.Children.Clear();
            _rail.Clear();
            for (var i = 0; i < _stepNames.Length; i++)
            {
                var row = new Grid { Height = 30 };
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(30) });
                row.ColumnDefinitions.Add(new ColumnDefinition());
                var num = new TextBlock { Text = (i + 1).ToString(), FontSize = 12, FontWeight = FontWeights.SemiBold, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
                var dot = new Border { Width = 28, Height = 28, CornerRadius = new CornerRadius(14), BorderThickness = new Thickness(1.5), Child = num };
                var label = new TextBlock { Text = _stepNames[i], FontSize = 14, Margin = new Thickness(14, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
                Grid.SetColumn(label, 1);
                row.Children.Add(dot);
                row.Children.Add(label);
                Steps.Children.Add(row);
                Border line = null;
                if (i < _stepNames.Length - 1)
                {
                    line = new Border { Width = 1.5, Height = 22, Margin = new Thickness(14, 4, 0, 4), HorizontalAlignment = HorizontalAlignment.Left };
                    Steps.Children.Add(line);
                }
                _rail.Add((dot, num, label, line));
            }
        }

        private void UpdateRail()
        {
            var accent = (Brush)FindResource("AccentDiagBrush");
            var stroke = (Brush)FindResource("StrokeBrush");
            for (var i = 0; i < _rail.Count; i++)
            {
                var (dot, num, label, line) = _rail[i];
                if (i < _index)
                {
                    dot.Background = (Brush)FindResource("AccentSoftBrush");
                    dot.BorderBrush = accent;
                    dot.Effect = null;
                    num.Text = "";
                    num.FontFamily = (FontFamily)FindResource("IconFont");
                    num.FontSize = 11;
                    num.Foreground = (Brush)FindResource("TextBrush");
                    label.Foreground = (Brush)FindResource("MutedBrush");
                    label.FontWeight = FontWeights.Normal;
                }
                else if (i == _index)
                {
                    dot.Background = accent;
                    dot.BorderBrush = Brushes.Transparent;
                    dot.Effect = (System.Windows.Media.Effects.Effect)FindResource("PurpleGlow");
                    num.Text = (i + 1).ToString();
                    num.FontFamily = (FontFamily)FindResource("TextFont");
                    num.FontSize = 12;
                    num.Foreground = Brushes.White;
                    label.Foreground = (Brush)FindResource("TextBrush");
                    label.FontWeight = FontWeights.SemiBold;
                }
                else
                {
                    dot.Background = Brushes.Transparent;
                    dot.BorderBrush = stroke;
                    dot.Effect = null;
                    num.Text = (i + 1).ToString();
                    num.FontFamily = (FontFamily)FindResource("TextFont");
                    num.FontSize = 12;
                    num.Foreground = (Brush)FindResource("FaintBrush");
                    label.Foreground = (Brush)FindResource("FaintBrush");
                    label.FontWeight = FontWeights.Normal;
                }
                if (line != null) line.Background = i < _index ? accent : stroke;
            }
        }

        // ------------------------------------------------------------------ dialogs
        internal Task<bool> Confirm(string title, string body, string ok, string cancel = "Cancel", bool danger = false)
        {
            DialogTitle.Text = title;
            DialogBody.Text = body;
            DialogOk.Content = ok;
            DialogOk.Style = (Style)FindResource(danger ? "DangerButton" : "PrimaryButton");
            DialogCancel.Content = cancel;
            DialogCancel.Visibility = cancel == null ? Visibility.Collapsed : Visibility.Visible;
            _dialog?.TrySetResult(false);
            _dialog = new TaskCompletionSource<bool>();
            DialogLayer.Visibility = Visibility.Visible;
            DialogLayer.BeginAnimation(OpacityProperty, new DoubleAnimation(0, 1, TimeSpan.FromMilliseconds(160)));
            var ease = new BackEase { EasingMode = EasingMode.EaseOut, Amplitude = 0.3 };
            DialogScale.BeginAnimation(ScaleTransform.ScaleXProperty, new DoubleAnimation(0.94, 1, TimeSpan.FromMilliseconds(220)) { EasingFunction = ease });
            DialogScale.BeginAnimation(ScaleTransform.ScaleYProperty, new DoubleAnimation(0.94, 1, TimeSpan.FromMilliseconds(220)) { EasingFunction = ease });
            // destructive confirmations focus the safe choice so Enter/Space can't trigger them by accident
            if (danger && cancel != null) DialogCancel.Focus(); else DialogOk.Focus();
            return _dialog.Task;
        }

        internal void ShowError(string title, string body) => _ = Confirm(title, body, "OK", null);

        private void CloseDialog(bool result)
        {
            DialogLayer.Visibility = Visibility.Collapsed;
            var d = _dialog;
            _dialog = null;
            d?.TrySetResult(result);
        }

        private void DialogOk_Click(object sender, RoutedEventArgs e) => CloseDialog(true);
        private void DialogCancel_Click(object sender, RoutedEventArgs e) => CloseDialog(false);

        // ------------------------------------------------------------------ chrome
        private void Minimize_Click(object sender, RoutedEventArgs e) => WindowState = WindowState.Minimized;
        private void Close_Click(object sender, RoutedEventArgs e) => Close();

        [DllImport("dwmapi.dll")] private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);

        private void StyleFrame()
        {
            try
            {
                var hwnd = new WindowInteropHelper(this).Handle;
                var dark = 1; DwmSetWindowAttribute(hwnd, 20, ref dark, 4);          // DWMWA_USE_IMMERSIVE_DARK_MODE
                var round = 2; DwmSetWindowAttribute(hwnd, 33, ref round, 4);        // DWMWA_WINDOW_CORNER_PREFERENCE = round
                var border = 0x00352323; DwmSetWindowAttribute(hwnd, 34, ref border, 4); // DWMWA_BORDER_COLOR (0x00BBGGRR)
            }
            catch { /* older Windows: square corners, fine */ }
        }
    }
}
