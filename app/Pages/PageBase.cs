using System.Threading.Tasks;
using System.Windows.Controls;
using NoHello.Core;

namespace NoHello.Pages
{
    /// <summary>
    /// A wizard/settings page. The shell owns the footer (Back / secondary / primary); pages describe it through these
    /// properties and call <see cref="Refresh"/> when they change.
    /// </summary>
    public class PageBase : UserControl
    {
        internal MainWindow Shell { get; set; }
        internal AppConfig Cfg => App.Config;

        /// <summary>True when opened from Settings for a single task (primary returns to Settings).</summary>
        public bool Standalone { get; set; }

        public string PrimaryText { get; protected set; } = "Continue";
        public bool PrimaryEnabled { get; protected set; } = true;
        public bool PrimaryVisible { get; protected set; } = true;
        public string SecondaryText { get; protected set; }
        public bool BackVisible { get; protected set; } = true;

        protected void Refresh() => Shell?.RefreshFooter(this);

        public virtual Task OnEnterAsync() => Task.CompletedTask;
        public virtual Task OnLeaveAsync() => Task.CompletedTask;
        /// <summary>Primary pressed. Return true to move on.</summary>
        public virtual Task<bool> OnPrimaryAsync() => Task.FromResult(true);
        public virtual void OnSecondary() { }
    }
}
