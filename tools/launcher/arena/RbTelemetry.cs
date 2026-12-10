// (10/12, feat/rb-delay-telemetry) the online rollback matches' telemetry lines (runtime/rb_tel.h): the game appends one line per
// match to build\work\rb_matches.jsonl; when the game has closed the launcher sends them all in ONE call (rb_match_add, the
// player's session, one insert of up to 20 rows into public.perf_sessions kind 'rb_match') and deletes the file.
// What a line holds: the match id (the same the lobby's ping log writes), the input delay (played, Auto / fixed, what Auto would
// choose), round trips, the transit of the other player's pads, rollbacks, stutters, desyncs. Nothing about the player: no name,
// account (the server adds the session's), address, room code, fighter or stage.
// launcher.ini telemetry = off: nothing collected (the game gets SSBU_RB_TELEMETRY=0) and nothing sent; a file left is deleted.
// SSBU_ARENA_RB_TELEMETRY_OUT=<file> (test): the request body is written there instead of being sent (the file is kept).
// Not signed in, or the server refuses: the file is kept for the next time (the game stops it at 256 KB).
using System;
using System.IO;
using System.Text;

namespace Arena
{
    public static partial class RbTelemetry
    {
        public static string File_ => Path.Combine(Core.Work, "rb_matches.jsonl");

        /// <summary>after the game closed (background thread): send the file's lines, then delete it. Never throws.</summary>
        public static void SendPending()
        {
            try
            {
                string f = File_;
                if (!File.Exists(f)) return;
                if (!Core.Telemetry) { File.Delete(f); Updater.Log("rb telemetry: off in the settings: the match lines were deleted, not sent"); return; }
                string body = Body(File.ReadAllLines(f, Encoding.UTF8), Updater.Current.ToString(3), Updater.Installed ? Updater.InstalledCommit() : null, out int rows);
                if (body == null) { File.Delete(f); return; }
                string test = Environment.GetEnvironmentVariable("SSBU_ARENA_RB_TELEMETRY_OUT");
                if (!string.IsNullOrEmpty(test)) { File.WriteAllText(test, body, new UTF8Encoding(false)); Updater.Log("rb telemetry (test): " + rows + " match line(s) written to " + test); return; }
                if (!Account.SignedIn) { Updater.Log("rb telemetry: not signed in: " + rows + " match line(s) kept for later"); return; }
                Account.Rest("POST", "/rest/v1/rpc/rb_match_add", body);
                File.Delete(f);
                Updater.Log("rb telemetry: " + rows + " match line(s) sent");
            }
            catch (Account.ArenaHttpException e) { Updater.Log("rb telemetry: not sent (" + e.Status + "): kept for later" + (e.Status == 404 ? " (the server has no rb_match_add yet)" : "")); }
            catch (Exception e) { Updater.Log("rb telemetry: not sent: " + e.Message); }
        }
    }
}
