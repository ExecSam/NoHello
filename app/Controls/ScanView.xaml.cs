using System;
using System.Collections.Generic;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Effects;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using NoHello.Core;

namespace NoHello.Controls
{
    public enum ScanTone { Brand, Ok, Warn, Error }

    /// <summary>Live camera surface with the NoHello scan-frame corners, face boxes and a placeholder state.</summary>
    public partial class ScanView : UserControl
    {
        private ScanTone _tone = ScanTone.Brand;
        private bool _scanning;

        public ScanView()
        {
            InitializeComponent();
            HorizontalAlignment = HorizontalAlignment.Left;
            VerticalAlignment = VerticalAlignment.Top;
            SizeChanged += (_, __) => UpdateClip();
        }

        /// <summary>Camera aspect (4:3); the view takes the largest such rectangle that fits, so faces are never cropped away.</summary>
        public double Aspect { get; set; } = 4.0 / 3.0;

        /// <summary>
        /// Sizes column <paramref name="col"/> of <paramref name="body"/> to the 4:3 preview that fits the available height,
        /// so the side panel sits right next to the video instead of floating at the far edge on wide layouts.
        /// </summary>
        public static void FitColumn(Grid body, int col, double reservedHeight = 0)
        {
            body.SizeChanged += (_, e) =>
            {
                double others = 0;
                for (var i = 0; i < body.ColumnDefinitions.Count; i++)
                    if (i != col && body.ColumnDefinitions[i].Width.IsAbsolute) others += body.ColumnDefinitions[i].Width.Value;
                var w = Math.Min(e.NewSize.Width - others, (e.NewSize.Height - reservedHeight) * 4.0 / 3.0);
                body.ColumnDefinitions[col].Width = new GridLength(Math.Max(120, w));
            };
        }

        protected override Size MeasureOverride(Size constraint)
        {
            var w = constraint.Width;
            var h = constraint.Height;
            if (double.IsInfinity(w) && double.IsInfinity(h)) { w = 640; h = 480; }
            else if (double.IsInfinity(w)) w = h * Aspect;
            else if (double.IsInfinity(h)) h = w / Aspect;
            var size = w / h > Aspect ? new Size(h * Aspect, h) : new Size(w, w / Aspect);
            base.MeasureOverride(size);
            return size;
        }

        private void UpdateClip()
        {
            Surface.Clip = new RectangleGeometry(new Rect(0, 0, ActualWidth, ActualHeight), 20, 20);
            if (_scanning) StartSweep();
        }

        public void ShowMessage(string text)
        {
            Img.Source = null;
            Boxes.Children.Clear();
            PlaceholderText.Text = text;
            Placeholder.Visibility = Visibility.Visible;
        }

        internal void SetFrame(BitmapSource bmp, Dictionary<string, object> d)
        {
            if (bmp == null) return;
            var w = d.Num("w", bmp.PixelWidth);
            var h = d.Num("h", bmp.PixelHeight);
            if (Math.Abs(FrameGrid.Width - w) > 0.5) FrameGrid.Width = w;
            if (Math.Abs(FrameGrid.Height - h) > 0.5) FrameGrid.Height = h;
            Img.Source = bmp;
            Placeholder.Visibility = Visibility.Collapsed;

            Boxes.Children.Clear();
            var faces = d.Arr("faces");
            if (faces == null) return;
            foreach (var f in faces)
            {
                if (!(f is Dictionary<string, object> fd)) continue;
                var b = fd.Arr("box");
                if (b == null || b.Length < 4) continue;
                double N(object o) => Convert.ToDouble(o, System.Globalization.CultureInfo.InvariantCulture);
                var r = new Rectangle
                {
                    Width = Math.Max(1, N(b[2])), Height = Math.Max(1, N(b[3])),
                    RadiusX = 18, RadiusY = 18, StrokeThickness = 2,
                    Stroke = new SolidColorBrush(Color.FromArgb(0x99, 0xFF, 0xFF, 0xFF)),
                };
                Canvas.SetLeft(r, N(b[0]));
                Canvas.SetTop(r, N(b[1]));
                Boxes.Children.Add(r);
            }
        }

        public ScanTone Tone
        {
            get => _tone;
            set
            {
                if (_tone == value) return;
                _tone = value;
                Color left, right;
                switch (value)
                {
                    case ScanTone.Ok: left = right = (Color)FindResource("OkColor"); break;
                    case ScanTone.Warn: left = right = (Color)FindResource("WarnColor"); break;
                    case ScanTone.Error: left = right = (Color)FindResource("ErrColor"); break;
                    default: left = (Color)FindResource("PurpleColor"); right = (Color)FindResource("CyanColor"); break;
                }
                Paint(TL, left); Paint(BL, left); Paint(TR, right); Paint(BR, right);
            }
        }

        private static void Paint(Path p, Color c)
        {
            var brush = new SolidColorBrush(((SolidColorBrush)p.Stroke).Color);
            p.Stroke = brush;
            brush.BeginAnimation(SolidColorBrush.ColorProperty, new ColorAnimation(c, TimeSpan.FromMilliseconds(250)));
            p.Effect = new DropShadowEffect { Color = c, BlurRadius = 22, ShadowDepth = 0, Opacity = 0.6 };
        }

        /// <summary>The scan line sweeps only while something is actively being scanned (enrol/test).</summary>
        public bool Scanning
        {
            get => _scanning;
            set
            {
                if (_scanning == value) return;
                _scanning = value;
                if (value) StartSweep();
                else
                {
                    ScanY.BeginAnimation(TranslateTransform.YProperty, null);
                    ScanLine.BeginAnimation(OpacityProperty, new DoubleAnimation(0, TimeSpan.FromMilliseconds(300)));
                }
            }
        }

        private void StartSweep()
        {
            if (ActualHeight <= 0) return;
            ScanLine.BeginAnimation(OpacityProperty, new DoubleAnimation(1, TimeSpan.FromMilliseconds(300)));
            ScanY.BeginAnimation(TranslateTransform.YProperty, new DoubleAnimation(-90, ActualHeight, TimeSpan.FromSeconds(2.4))
            {
                RepeatBehavior = RepeatBehavior.Forever,
                EasingFunction = new SineEase { EasingMode = EasingMode.EaseInOut },
            });
        }
    }
}
