using System;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Animation;
using NoHello.Controls;
using NoHello.Core;

namespace NoHello.Pages
{
    public partial class EnrollPage : PageBase
    {
        private enum State { Idle, Running, Done, Failed }
        private State _state = State.Idle;
        private EngineSession _preview, _enroll;
        private bool _active;
        private string _arrowDir;
        private string _doneResult, _doneMessage;
        private int _gen;

        public EnrollPage()
        {
            InitializeComponent();
            ScanView.FitColumn(Body, 0);
        }

        public override Task OnEnterAsync()
        {
            _active = true;
            SetState(State.Idle);
            StartPreview();
            return Task.CompletedTask;
        }

        public override async Task OnLeaveAsync()
        {
            _active = false;
            _gen++;
            View.Scanning = false;
            await Task.WhenAll(Engines.Stop(ref _preview), Engines.Stop(ref _enroll));
        }

        private void SetState(State s)
        {
            _state = s;
            switch (s)
            {
                case State.Idle:
                    PrimaryText = "Start scan"; PrimaryEnabled = true; SecondaryText = null; BackVisible = true;
                    Ring.AnimateTo(0); Percent.Text = "0%"; StepText.Text = "Ready";
                    HintText.Text = "Check you're centred in the frame, then start the scan.";
                    ShowPrompt(null);
                    View.Scanning = false;
                    break;
                case State.Running:
                    PrimaryText = "Scanning…"; PrimaryEnabled = false; SecondaryText = "Cancel"; BackVisible = false;
                    View.Scanning = true;
                    break;
                case State.Done:
                    PrimaryText = Standalone ? "Done" : "Continue"; PrimaryEnabled = true; SecondaryText = "Scan again"; BackVisible = true;
                    View.Scanning = false;
                    View.Tone = ScanTone.Ok;
                    Ring.AnimateTo(1); Percent.Text = "100%"; StepText.Text = "Face saved";
                    HintText.Text = "Got it. Next, check that NoHello recognises you.";
                    if (Standalone) HintText.Text = "Got it. Your new face scan is saved.";
                    ShowPrompt(null);
                    break;
                case State.Failed:
                    PrimaryText = "Try again"; PrimaryEnabled = true; SecondaryText = null; BackVisible = true;
                    View.Scanning = false;
                    View.Tone = ScanTone.Error;
                    StepText.Text = "Not saved";
                    ShowPrompt(null);
                    break;
            }
            Refresh();
        }

        private void StartPreview()
        {
            var gen = ++_gen;
            View.ShowMessage("Starting camera…");
            _preview = Engines.Start(Cfg, Dispatcher, m =>
            {
                if (m.Type != "frame" || gen != _gen) return;
                View.SetFrame(m.Frame, m.Data);
                var (text, tone) = Hints.Describe(m.Data.Str("hint"));
                View.Tone = tone;
                if (_state == State.Idle && text != null) HintText.Text = text;
            }, (code, err) =>
            {
                if (gen != _gen || !_active) return;
                _preview = null;
                if (code != 0 && code != 5) { View.ShowMessage(Hints.EngineExit(code, err)); View.Tone = ScanTone.Error; }
            }, "preview", "--camera", Cfg.CameraIndex.ToString());
        }

        public override async Task<bool> OnPrimaryAsync()
        {
            if (_state == State.Done) return true;
            // Idle or Failed -> start enrolment. Release the preview's camera first.
            var gen = ++_gen;
            SetState(State.Running);
            Ring.AnimateTo(0); Percent.Text = "0%"; StepText.Text = "Starting…";
            HintText.Text = "Opening the camera…";
            await Engines.Stop(ref _preview);
            if (gen != _gen || !_active) return false;
            _doneResult = null; _doneMessage = null;
            Log.Info("enrolment started for " + Cfg.Username);
            _enroll = Engines.Start(Cfg, Dispatcher, m => OnEnrollMessage(gen, m), (c, e) => OnEnrollExit(gen, c, e),
                "enroll", "--user", Cfg.Username, "--camera", Cfg.CameraIndex.ToString(), "--stream");
            return false;
        }

        private void OnEnrollMessage(int gen, EngineMessage m)
        {
            if (gen != _gen) return;
            if (m.Type == "frame")
            {
                View.SetFrame(m.Frame, m.Data);
                var d = m.Data;
                var p = d.Num("progress", -1);
                if (p >= 0) { Ring.AnimateTo(p); Percent.Text = $"{Math.Round(p * 100):0}%"; }
                var step = (int)d.Num("step", 0);
                var steps = (int)d.Num("steps", 0);
                if (steps > 0) StepText.Text = $"Pose {Math.Min(step + 1, steps)} of {steps}";
                ShowPrompt(d.Str("prompt"));
                var (text, tone) = Hints.Describe(d.Str("hint"));
                View.Tone = tone == ScanTone.Ok ? ScanTone.Brand : tone;
                var status = d.Str("status");
                HintText.Text = status == "lowlive" ? "Hmm, that doesn't look like a live face. Face the light and keep your whole face in view."
                    : status == "pose" ? "Follow the arrow, slowly."
                    : d.Str("hint") == "ok" ? "Hold still for a moment at each pose." : text ?? HintText.Text;
            }
            else if (m.Type == "done")
            {
                _doneResult = m.Data.Str("result");
                _doneMessage = m.Data.Str("message");
            }
            else if (m.Type == "error")
            {
                _doneResult = "error";
                _doneMessage = m.Data.Str("message");
            }
        }

        private void OnEnrollExit(int gen, int code, string err)
        {
            if (gen != _gen || !_active) return;
            _enroll = null;
            if (code == 0 && (_doneResult == null || _doneResult == "ok"))
            {
                Log.Info("enrolment finished OK");
                SetState(State.Done);
                StartPreview();
                return;
            }
            Log.Warn($"enrolment failed: code={code} result={_doneResult} msg={_doneMessage ?? err}");
            SetState(State.Failed);
            HintText.Text = code == 5 || _doneResult == "cancelled"
                ? "Scan cancelled. Nothing was saved."
                : code == 2 ? Hints.EngineExit(code, err)
                : (_doneMessage ?? "").Contains("timed out") || (_doneMessage ?? "").Contains("too few")
                    ? "NoHello couldn't capture enough clear views of your face. Check the lighting and that your whole face is in the frame, then try again."
                    : (_doneMessage ?? Hints.EngineExit(code, err));
            StartPreview();
        }

        public override async void OnSecondary()
        {
            if (_state == State.Running)
            {
                _gen++;
                await Engines.Stop(ref _enroll);
                if (!_active) return;
                SetState(State.Idle);
                HintText.Text = "Scan cancelled. Nothing was saved.";
                StartPreview();
            }
            else if (_state == State.Done)
            {
                await OnPrimaryAsyncRestart();
            }
        }

        private Task OnPrimaryAsyncRestart()
        {
            _state = State.Idle;
            return OnPrimaryAsync();
        }

        private void ShowPrompt(string prompt)
        {
            if (string.IsNullOrEmpty(prompt))
            {
                PromptPill.BeginAnimation(OpacityProperty, new DoubleAnimation(0, TimeSpan.FromMilliseconds(200)));
                return;
            }
            if (PromptText.Text != prompt || PromptPill.Opacity < 0.5)
            {
                PromptText.Text = prompt;
                PromptPill.BeginAnimation(OpacityProperty, new DoubleAnimation(1, TimeSpan.FromMilliseconds(220)));
            }
            var p = prompt.ToLowerInvariant();
            var dir = p.Contains("left") ? "left" : p.Contains("right") ? "right" : p.Contains(" up") || p.Contains("raise") ? "up" : p.Contains("down") || p.Contains("lower") ? "down" : "center";
            if (dir == _arrowDir) return;
            _arrowDir = dir;
            Arrow.Text = dir == "left" ? "" : dir == "right" ? "" : dir == "up" ? "" : dir == "down" ? "" : "";
            var horizontal = dir == "left" || dir == "right";
            var sign = dir == "left" || dir == "up" ? -1 : 1;
            ArrowMove.BeginAnimation(TranslateTransform.XProperty, null);
            ArrowMove.BeginAnimation(TranslateTransform.YProperty, null);
            ArrowMove.X = ArrowMove.Y = 0;
            if (dir == "center")
            {
                Arrow.BeginAnimation(OpacityProperty, new DoubleAnimation(0.35, 1, TimeSpan.FromSeconds(0.8)) { AutoReverse = true, RepeatBehavior = RepeatBehavior.Forever });
                return;
            }
            Arrow.BeginAnimation(OpacityProperty, null);
            var a = new DoubleAnimation(0, 6 * sign, TimeSpan.FromSeconds(0.55))
            {
                AutoReverse = true, RepeatBehavior = RepeatBehavior.Forever,
                EasingFunction = new SineEase { EasingMode = EasingMode.EaseInOut },
            };
            ArrowMove.BeginAnimation(horizontal ? TranslateTransform.XProperty : TranslateTransform.YProperty, a);
        }
    }
}
