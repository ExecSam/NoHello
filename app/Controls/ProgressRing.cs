using System;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Animation;

namespace NoHello.Controls
{
    /// <summary>Circular progress ring with the purple→cyan accent and a soft glow on the arc.</summary>
    public sealed class ProgressRing : FrameworkElement
    {
        public static readonly DependencyProperty ValueProperty = DependencyProperty.Register(
            nameof(Value), typeof(double), typeof(ProgressRing), new FrameworkPropertyMetadata(0.0, FrameworkPropertyMetadataOptions.AffectsRender));
        public static readonly DependencyProperty ThicknessProperty = DependencyProperty.Register(
            nameof(Thickness), typeof(double), typeof(ProgressRing), new FrameworkPropertyMetadata(6.0, FrameworkPropertyMetadataOptions.AffectsRender));

        public double Value { get => (double)GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public double Thickness { get => (double)GetValue(ThicknessProperty); set => SetValue(ThicknessProperty, value); }

        private static readonly Brush Track = Freeze(new SolidColorBrush(Color.FromRgb(0x1E, 0x1E, 0x2E)));
        private static readonly Brush Arc = Freeze(new LinearGradientBrush(Color.FromRgb(0xA3, 0x3C, 0xFF), Color.FromRgb(0x22, 0xB8, 0xFF), 45));
        private static readonly Brush ArcGlow = Freeze(new LinearGradientBrush(Color.FromArgb(0x55, 0xA3, 0x3C, 0xFF), Color.FromArgb(0x55, 0x22, 0xB8, 0xFF), 45));

        private static Brush Freeze(Brush b) { b.Freeze(); return b; }

        /// <summary>Animate to a new value instead of jumping.</summary>
        public void AnimateTo(double v)
        {
            v = Math.Max(0, Math.Min(1, v));
            BeginAnimation(ValueProperty, new DoubleAnimation(v, TimeSpan.FromMilliseconds(350)) { EasingFunction = new CubicEase { EasingMode = EasingMode.EaseOut } });
        }

        protected override void OnRender(DrawingContext dc)
        {
            var t = Thickness;
            var size = Math.Min(ActualWidth, ActualHeight);
            if (size <= t * 2) return;
            var c = new Point(ActualWidth / 2, ActualHeight / 2);
            var r = size / 2 - t * 1.5;
            dc.DrawEllipse(null, new Pen(Track, t), c, r, r);
            var v = Math.Max(0, Math.Min(1, Value));
            if (v <= 0.001) return;
            Geometry g;
            if (v >= 0.999)
                g = new EllipseGeometry(c, r, r);
            else
            {
                var a = v * 2 * Math.PI;
                var start = new Point(c.X, c.Y - r);
                var end = new Point(c.X + r * Math.Sin(a), c.Y - r * Math.Cos(a));
                var fig = new PathFigure { StartPoint = start, IsClosed = false };
                fig.Segments.Add(new ArcSegment(end, new Size(r, r), 0, v > 0.5, SweepDirection.Clockwise, true));
                g = new PathGeometry(new[] { fig });
            }
            dc.DrawGeometry(null, new Pen(ArcGlow, t * 2.6) { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round }, g);
            dc.DrawGeometry(null, new Pen(Arc, t) { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round }, g);
        }
    }
}
