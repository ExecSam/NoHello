using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Imaging;
using NoHello.Controls;
using NoHello.Core;

namespace NoHello.Pages
{
    public partial class CameraPage : PageBase
    {
        private EngineSession _probe, _preview;
        private int _selected = -1;
        private readonly List<(int index, Border card)> _cards = new List<(int, Border)>();
        private bool _active;
        private int _previewGen;
        private int _pendingPick = -1;

        public CameraPage()
        {
            InitializeComponent();
            ScanView.FitColumn(Body, 0, 38);
            PrimaryText = "Use this camera";
            PrimaryEnabled = false;
            SpinnerRot.BeginAnimation(RotateTransform.AngleProperty, new DoubleAnimation(0, 360, TimeSpan.FromSeconds(0.9)) { RepeatBehavior = RepeatBehavior.Forever });
        }

        public override Task OnEnterAsync()
        {
            _active = true;
            PrimaryText = Standalone ? "Save camera" : "Use this camera";
            Refresh();
            Probe();
            return Task.CompletedTask;
        }

        public override async Task OnLeaveAsync()
        {
            _active = false;
            var a = Engines.Stop(ref _probe);
            var b = Engines.Stop(ref _preview);
            await Task.WhenAll(a, b);
        }

        public override Task<bool> OnPrimaryAsync()
        {
            if (_selected < 0) return Task.FromResult(false);
            Cfg.CameraIndex = _selected;
            try { Cfg.Save(); }
            catch (Exception ex)
            {
                Log.Error("saving camera failed", ex);
                Shell.ShowError("Couldn't save the camera", ex.Message);
                return Task.FromResult(false);
            }
            Log.Info("camera selected: " + _selected);
            return Task.FromResult(true);
        }

        private async void Rescan_Click(object sender, RoutedEventArgs e)
        {
            await Engines.Stop(ref _preview);
            Probe();
        }

        private void Probe()
        {
            CamList.Children.Clear();
            _cards.Clear();
            Searching.Visibility = Visibility.Visible;
            RescanButton.IsEnabled = false;
            SetHint("Looking for cameras…", ScanTone.Brand, false);
            View.ShowMessage("Looking for cameras…");
            Engines.Stop(ref _probe);
            _probe = Engines.Start(Cfg, Dispatcher, OnProbeMessage, OnProbeExit, "cameras");
        }

        private void OnProbeMessage(EngineMessage m)
        {
            if (m.Type != "cameras" || !_active) return;
            var cams = m.Data.Arr("cameras")?.OfType<Dictionary<string, object>>().ToList() ?? new List<Dictionary<string, object>>();
            foreach (var c in cams) AddCard(c);
            if (cams.Count == 0) return;
            // selected once the probe process has exited, so it never competes with the preview for the camera
            _pendingPick = cams.Any(c => (int)c.Num("index") == Cfg.CameraIndex) ? Cfg.CameraIndex : (int)cams[0].Num("index");
        }

        private void OnProbeExit(int code, string err)
        {
            _probe = null;
            Searching.Visibility = Visibility.Collapsed;
            RescanButton.IsEnabled = true;
            if (!_active) return;
            if (_cards.Count == 0)
            {
                var msg = code == 0 || code == 2 ? "No camera found. Plug in a webcam, then choose Search again." : Hints.EngineExit(code, err);
                View.ShowMessage(msg);
                SetHint("No camera found", ScanTone.Error, true);
            }
            else if (_pendingPick >= 0)
            {
                var p = _pendingPick;
                _pendingPick = -1;
                Select(p);
            }
        }

        private void AddCard(Dictionary<string, object> c)
        {
            var index = (int)c.Num("index");
            var img = new Image { Source = c.TryGetValue("thumbImage", out var t) ? t as BitmapSource : null, Stretch = Stretch.UniformToFill, Height = 104 };
            var imgHost = new Border { CornerRadius = new CornerRadius(10), Height = 104, Background = (Brush)FindResource("RaisedBrush"), Child = img };
            imgHost.Loaded += (_, __) => imgHost.Clip = new RectangleGeometry(new Rect(0, 0, imgHost.ActualWidth, imgHost.ActualHeight), 10, 10);
            var title = new TextBlock { Text = "Camera " + (index + 1), FontSize = 13.5, FontWeight = FontWeights.SemiBold, Foreground = (Brush)FindResource("TextBrush"), Margin = new Thickness(2, 10, 0, 0) };
            var w = c.Num("w"); var h = c.Num("h");
            var sub = new TextBlock { Text = w > 0 ? $"{w:0} × {h:0}" : "", Style = (Style)FindResource("Small"), Margin = new Thickness(2, 1, 0, 0) };
            var stack = new StackPanel();
            stack.Children.Add(imgHost);
            stack.Children.Add(title);
            stack.Children.Add(sub);
            var card = new Border
            {
                Padding = new Thickness(8, 8, 8, 10), CornerRadius = new CornerRadius(14), BorderThickness = new Thickness(1.5),
                BorderBrush = (Brush)FindResource("StrokeBrush"), Background = (Brush)FindResource("SurfaceBrush"),
                Margin = new Thickness(0, 0, 4, 12), Cursor = System.Windows.Input.Cursors.Hand, Child = stack, Focusable = true,
            };
            card.MouseLeftButtonUp += (_, __) => Select(index);
            card.KeyDown += (_, e) => { if (e.Key == System.Windows.Input.Key.Space || e.Key == System.Windows.Input.Key.Enter) Select(index); };
            CamList.Children.Add(card);
            _cards.Add((index, card));
        }

        private async void Select(int index)
        {
            if (!_active) return;
            _selected = index;
            foreach (var (i, card) in _cards)
            {
                card.BorderBrush = (Brush)FindResource(i == index ? "AccentDiagBrush" : "StrokeBrush");
                card.Background = (Brush)FindResource(i == index ? "RaisedBrush" : "SurfaceBrush");
            }
            PrimaryEnabled = true;
            Refresh();
            var gen = ++_previewGen;
            View.ShowMessage("Starting camera " + (index + 1) + "…");
            SetHint("Starting preview…", ScanTone.Brand, false);
            await Engines.Stop(ref _preview);
            if (gen != _previewGen || !_active) return;
            _preview = Engines.Start(Cfg, Dispatcher, OnPreview, (code, err) => OnPreviewExit(gen, code, err), "preview", "--camera", index.ToString());
        }

        private void OnPreview(EngineMessage m)
        {
            if (m.Type != "frame") return;
            View.SetFrame(m.Frame, m.Data);
            var (text, tone) = Hints.Describe(m.Data.Str("hint"));
            if (text != null) SetHint(text, tone, true);
            View.Tone = tone;
        }

        private void OnPreviewExit(int gen, int code, string err)
        {
            if (gen != _previewGen || !_active) return;
            _preview = null;
            if (code == 5 || code == 0) return;
            View.ShowMessage(Hints.EngineExit(code, err));
            View.Tone = ScanTone.Error;
            SetHint("This camera isn't working", ScanTone.Error, true);
        }

        private void SetHint(string text, ScanTone tone, bool strong)
        {
            HintText.Text = text;
            HintText.Foreground = (Brush)FindResource(strong ? "TextBrush" : "MutedBrush");
            HintDot.Fill = (Brush)FindResource(tone == ScanTone.Ok ? "OkBrush" : tone == ScanTone.Warn ? "WarnBrush" : tone == ScanTone.Error ? "ErrBrush" : "FaintBrush");
        }
    }
}
