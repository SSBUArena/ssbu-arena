// SPDX-License-Identifier: GPL-3.0-or-later
// (os-light) --play-ranked (OpenSmash Ultimate's "Ranked" card): the launcher opens as usual (updates, file checks, the shared
// game data's relink, the shader preparation, the online pass and its renewal, crash reports: all of PLAY) and presses PLAY
// for the player once it is ready, online. The game opens on the Arena menu, where Online Ranked is the "Ranked" tile:
// the game has no switch that enters it by itself (that would be a runtime change, so a new game code). Signed in to SSBU
// Arena, or with an online pass handed over by OpenSmash (Handoff.cs); with neither, Arena's own sign-in shows and PLAY
// follows the sign-in. Given up after 15 minutes (a dialog the player left open, a setup that needs the player).
// JSON lines on stdout for the launcher that started it: {"ev":"play","state":"launching"|"game_started"|"game_exited"|"gave_up"}.
using System;
using System.Windows;
using System.Windows.Threading;

namespace Arena
{
    public partial class MainWindow
    {
        DispatcherTimer autoPlayTimer;
        DateTime autoPlayUntil;
        bool autoPlay, accountChecked, autoLoginShown;

        /// <summary>at the window's start (App.PlayRanked) or from a second launcher: PLAY as soon as the launcher is ready</summary>
        public void RequestAutoPlay(string from)
        {
            autoPlay = true;
            autoLoginShown = false;
            autoPlayUntil = DateTime.UtcNow.AddMinutes(15);
            Updater.Log("play-ranked: PLAY when ready (" + from + ")");
            if (game != null) { FromTray(); autoPlay = false; return; }      // already playing: only shown
            if (autoPlayTimer == null)
            {
                autoPlayTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
                autoPlayTimer.Tick += (s, e) => AutoPlayTick();
            }
            autoPlayTimer.Start();
        }

        void AutoPlayStop() { autoPlay = false; autoPlayTimer?.Stop(); }

        void AutoPlayTick()
        {
            if (!autoPlay) { AutoPlayStop(); return; }
            if (DateTime.UtcNow > autoPlayUntil)
            {
                AutoPlayStop();
                Updater.Log("play-ranked: given up (the launcher was not ready in 15 minutes)");
                App.PlayEvent(OsProtocol.Event("play", "state", "gave_up"));
                return;
            }
            if (game != null) { AutoPlayStop(); return; }
            // the launcher's own work first: the file checks, a setup or an update, the shader preparation, a question on screen
            if (checks == null || setupProc != null || updating != null || prep != null || !accountChecked) return;
            if (SetupOverlay.Visibility == Visibility.Visible || Dialog.Visibility == Visibility.Visible) return;
            if (!Account.SignedIn && !Handoff.Active)
            {
                if (!autoLoginShown)
                {
                    autoLoginShown = true;
                    if (LoginOverlay.Visibility != Visibility.Visible) ShowLogin();      // (usually the start's own resume showed it already)
                    Updater.Log("play-ranked: waiting for the sign-in");
                    App.PlayEvent(OsProtocol.Event("play", "state", "sign_in"));
                }
                return;      // after the sign-in the next tick plays
            }
            if (LoginOverlay.Visibility == Visibility.Visible) return;
            AutoPlayStop();
            if (Core.HasOnline && !Core.Online)
            {
                // Ranked is online: the player asked for it from OpenSmash, so online is turned on (kept, as the switch does)
                Core.Online = true; OnlineBox.IsChecked = true; RefreshOnline();
                Updater.Log("play-ranked: online was off: turned on for Ranked");
            }
            Updater.Log("play-ranked: PLAY (" + (Account.SignedIn ? "Arena's own sign-in" : "online pass from OpenSmash, " + Handoff.From) + ")");
            App.PlayEvent(OsProtocol.Event("play", "state", "launching"));
            Play_Click(null, null);
        }
    }
}
