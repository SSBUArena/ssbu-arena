// SPDX-License-Identifier: GPL-3.0-or-later
// (os-protocol-v2) --page <page> --opensmash [--ticket-stdin]: one page of Arena's window for OpenSmash Ultimate's "SSBU Arena"
// settings (App.OsPage). The page as --page opens it, with nothing else around it: the other tabs, the logo's link and "Back to home" (Home_Click
// does nothing) and the settings button hidden, no PLAY (Play_Click returns), no sign-in screen over it (MainWindow.ResumeAccount: a tool's launcher), the
// X closes it (never to the notification area), no update check (Updater.ForceOff). A ticket in the pipe is taken as --play takes it
// (Handoff.cs). Arena's own launcher (no --opensmash) is not changed by any of this.
using System.Windows;
using System.Windows.Controls;

namespace Arena
{
    public partial class MainWindow
    {
        void OsPageApply()
        {
            if (App.OsPage == null) return;
            Title = "SSBU Arena - " + App.OsPage;
            foreach (var t in new[] { TabHome, TabReplays, TabLeaderboard, TabCommunity, TabChanges, TabSettings })
                if (t.IsChecked != true) t.Visibility = Visibility.Collapsed;
                else t.Visibility = Visibility.Visible;
            TabOpenSmash.Visibility = Visibility.Collapsed;
            GearButton.Visibility = Visibility.Collapsed;
            PlayButton.Visibility = Visibility.Collapsed;
            SettingsBack.Visibility = Visibility.Collapsed;      // ("Back to home": Home_Click does nothing here)
            if (NavBar.Children.Count > 0 && NavBar.Children[0] is Button logo) logo.IsHitTestVisible = false;
            Updater.Log("page (OpenSmash): " + App.OsPage + (Handoff.Active ? ", online pass handed over" : ""));
        }
    }
}
