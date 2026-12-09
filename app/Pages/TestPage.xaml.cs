using System;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Animation;
using NoHello.Controls;
using NoHello.Core;

namespace NoHello.Pages
{
    public partial class TestPage : PageBase
    {
        // Engine thresholds (nohello_engine.py MATCH_THRESHOLD / LIVE_THRESHOLD); only used to draw the tick marks.
        private const double MatchThreshold = 0.45, LiveThreshold = 0.60;
        private const double BarWidth = 218;
        private EngineSession _verify;
        private bool _active, _gotResult, _everMatched;
        private int _gen;

        public TestPage()
        {
            InitializeComponent();
            ScanView.FitColumn(Body, 0);
            PrimaryText = "Continue";
            Loaded += (_, __) =>
            {
                MatchMark.Margin = new Thickness(BarScale(MatchThreshold) - 1, -3, 0, -3);
                LiveMark.Margin = new Thickness(LiveThreshold * BarWidth - 1, -3, 0, -3);
            };
        }

        // cosine similarity rarely exceeds ~0.8 even for the same person; scale so the bar uses its full width
        private static double BarScale(double score) => Math.Max(0, Math.Min(1, score / 0.8)) * BarWidth;

        public override Task OnEnterAsync()
        {
            _active = true;
            _everMatched = false;
            PrimaryText = Standalone ? "Done" : "Continue";
            Refresh();
            StartVerify();
            return Task.CompletedTask;
        }

        public override async Task OnLeaveAsync()
        {
            _active = false;
            _gen++;
            View.Scanning = false;
            await Engines.Stop(ref _verify);
        }

        public override Task<bool> OnPrimaryAsync() => Task.FromResult(true);

        private async void StartVerify()
        {
            var gen = ++_gen;
            _gotResult = false;
            await Engines.Stop(ref _verify);
            if (gen != _gen || !_active) return;
            SetBadge("Scanning…", "Hold still and look at the camera", "", "RaisedBrush", "MutedBrush");
            Actions.Visibility = Visibility.Collapsed;
            PrimaryEnabled = _everMatched;
            Refresh();
            View.ShowMessage("Starting camera…");
            View.Tone = ScanTone.Brand;
            View.Scanning = true;
            SetBar(MatchBar, 0, MatchText, "Waiting for a face");
            SetBar(LiveBar, 0, LiveText, "Waiting for a face");
            var timeout = Math.Max(Cfg.TimeoutSec, 10) + 5;
            _verify = Engines.Start(Cfg, Dispatcher, m => OnMessage(gen, m), (c, e) => OnExit(gen, c, e),
                "verify", "--user", Cfg.Username, "--camera", Cfg.CameraIndex.ToString(), "--stream", "--timeout", timeout.ToString());
        }

        private void OnMessage(int gen, EngineMessage m)
        {
            if (gen != _gen) return;
            var d = m.Data;
            if (m.Type == "frame")
            {
                View.SetFrame(m.Frame, d);
                if (d.ContainsKey("score"))
                {
                    var s = d.Num("score");
                    var l = d.Num("live");
                    SetBar(MatchBar, BarScale(s), MatchText, $"{s:0.00} (needs {MatchThreshold:0.00})");
                    SetBar(LiveBar, Math.Max(0, Math.Min(1, l)) * BarWidth, LiveText, $"{l:0.00} (needs {LiveThreshold:0.00})");
                    View.Tone = d.Bool("matched") ? ScanTone.Ok : ScanTone.Brand;
                }
                var hint = d.Str("hint");
                if (hint != null && hint != "ok") { var (t, tone) = Hints.Describe(hint); if (t != null) ResultSub.Text = t; View.Tone = tone; }
                else if (!_gotResult) ResultSub.Text = "Hold still and look at the camera";
            }
            else if (m.Type == "result")
            {
                _gotResult = true;
                ShowResult(d.Str("result"), d.Num("score"), d.Num("live"), (int)d.Num("ms"));
            }
            else if (m.Type == "error")
            {
                _gotResult = true;
                Fail(d.Str("message") ?? "The face engine reported an error.");
            }
        }

        private void OnExit(int gen, int code, string err)
        {
            if (gen != _gen || !_active) return;
            _verify = null;
            View.Scanning = false;
            if (!_gotResult)
            {
                if (code == 3) Fail("No face scan is saved yet. Choose “Scan my face again”.");
                else if (code == 0) ShowResult("match", 0, 0, 0);
                else Fail(Hints.EngineExit(code, err));
            }
            Actions.Visibility = Visibility.Visible;
            PrimaryEnabled = true;
            Refresh();
        }

        private void ShowResult(string result, double score, double live, int ms)
        {
            View.Scanning = false;
            Log.Info($"test verify result={result} score={score:0.000} live={live:0.000} ms={ms}");
            if (score > 0 || live > 0)
            {
                // final numbers = the engine's verdict (same values engine.log / Settings "Recent scans" show),
                // not whichever frame happened to arrive last
                SetBar(MatchBar, BarScale(score), MatchText, $"{score:0.00} (needs {MatchThreshold:0.00})");
                SetBar(LiveBar, Math.Max(0, Math.Min(1, live)) * BarWidth, LiveText, $"{live:0.00} (needs {LiveThreshold:0.00})");
            }
            switch (result)
            {
                case "match":
                    _everMatched = true;
                    View.Tone = ScanTone.Ok;
                    SetBadge("It's you", ms > 0 ? $"Recognised in {ms / 1000.0:0.0} s" : "Recognised", "", "OkBrush", "BgBrush");
                    break;
                case "nomatch":
                    View.Tone = ScanTone.Warn;
                    SetBadge("Not recognised", live > 0 && live < LiveThreshold ? "Face found, but it didn't pass the real-person check. Try better lighting." : "Try again, or scan your face again in this light.", "", "WarnBrush", "BgBrush");
                    break;
                case "timeout":
                    View.Tone = ScanTone.Warn;
                    SetBadge("Timed out", "NoHello couldn't get a clear look at you in time.", "", "WarnBrush", "BgBrush");
                    break;
                case "nocamera":
                    Fail("The camera couldn't be opened. Close other apps that might be using it and try again.");
                    break;
                default:
                    Fail("The check didn't complete. Details are in engine.log.");
                    break;
            }
        }

        private void Fail(string msg)
        {
            View.Tone = ScanTone.Error;
            View.Scanning = false;
            SetBadge("Something's wrong", msg, "", "ErrBrush", "BgBrush");
        }

        private void SetBadge(string title, string sub, string icon, string bg, string fg)
        {
            ResultTitle.Text = title;
            ResultSub.Text = sub;
            BadgeIcon.Text = icon;
            BadgeBg.Fill = (Brush)FindResource(bg);
            BadgeIcon.Foreground = (Brush)FindResource(fg);
        }

        private static void SetBar(FrameworkElement bar, double width, System.Windows.Controls.TextBlock label, string text)
        {
            bar.BeginAnimation(WidthProperty, new DoubleAnimation(Math.Max(0, width), TimeSpan.FromMilliseconds(220)));
            label.Text = text;
        }

        private void Retry_Click(object sender, RoutedEventArgs e) => StartVerify();

        private async void Reenrol_Click(object sender, RoutedEventArgs e)
        {
            if (Standalone) await Shell.OpenFromSettings(new EnrollPage());
            else await Shell.GoTo<EnrollPage>();
        }
    }
}
