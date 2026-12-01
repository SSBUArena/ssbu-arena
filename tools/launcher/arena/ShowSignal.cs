// SPDX-License-Identifier: GPL-3.0-or-later
using System;

namespace Arena
{
    /// <summary>(fix/launcher-show-null-0279) App.OnlyLauncher's "show" signal: a second launcher asks the first one to come to
    /// the screen. Its background thread forwarded it with Application.Current.Dispatcher.BeginInvoke; when the signal came as
    /// the application had no Application.Current any more (it was closing, or not made yet), that threw a
    /// NullReferenceException on the background thread, which ends the launcher with a crash report ("background thread, the
    /// launcher closes", Arena.App.&lt;OnlyLauncher&gt;b__0: 4 reports from 2 PCs, 27-29/11, 0.2.77 and 0.2.78, one of them at
    /// the update window). Now a signal with no application, or whose forwarding throws, is left: there is no window to show
    /// then. SSBU_ARENA_SHOW_GUARD=0: as 0.2.78.</summary>
    public static class ShowSignal
    {
        public static bool Guard => Environment.GetEnvironmentVariable("SSBU_ARENA_SHOW_GUARD") != "0";

        /// <summary>One signal: app is Application.Current (null: none), forward hands the work to its dispatcher.
        /// true: forwarded; false: left (guarded). Without the guard it does what 0.2.78 did, null or not.</summary>
        public static bool Forward<TApp>(TApp app, Action<TApp> forward) where TApp : class
        {
            if (!Guard) { forward(app); return true; }
            if (app == null) return false;
            try { forward(app); return true; }
            catch (Exception e) when (e is NullReferenceException || e is InvalidOperationException || e is ObjectDisposedException) { return false; }
        }
    }
}
