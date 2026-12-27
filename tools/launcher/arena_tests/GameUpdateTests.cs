// SPDX-License-Identifier: GPL-3.0-or-later
// GameUpdate.cs: only the game's update 13.0.5 is taken; an install made from 13.0.2 / 13.0.4 is told what it needs.
using System;

namespace Arena.Tests
{
    static partial class Program
    {
        static void GameUpdateTests()
        {
            Check(GameUpdate.Refused("13.0.2") && GameUpdate.Refused("13.0.4") && !GameUpdate.Refused("13.0.5") && !GameUpdate.Refused(null), "only 13.0.5 is taken");
            Check(GameUpdate.FromState("{\n \"done\": {},\n \"game_version\": \"13.0.4\"}") == "13.0.4" && GameUpdate.FromState("{}") == null && GameUpdate.FromState(null) == null, "state.json's version");
            Check(GameUpdate.FromFileName(@"D:\13.0.4 files\Smash [01006A800016E800][v2031616].nsp") == "13.0.5", "the file's number, not the folder's name");
            Check(GameUpdate.FromFileName("Smash [v1966080].nsz") == "13.0.4" && GameUpdate.FromFileName("Smash [V1835008].nsz") == "13.0.2" && GameUpdate.FromFileName("Smash 13.0.4.nsp") == "13.0.4", "older updates by name");
            Check(GameUpdate.FromFileName("update.nsp") == null && GameUpdate.FromFileName("Smash [v0].nsp") == null && GameUpdate.FromFileName(null) == null, "a name that does not say");
            Check(GameUpdate.FileProblem("Smash [v1966080].nsp").Contains("13.0.4") && GameUpdate.FileProblem("a 13.0.3.nsp") != null, "an older update is refused in the field");
            Check(GameUpdate.FileProblem("Smash [v2031616].nsp") == null && GameUpdate.FileProblem("update.nsp") == null, "13.0.5 and unknown names go on");
            string own = GameUpdate.Text("13.0.4", false), os = GameUpdate.Text("13.0.4", true);
            Check(own.Contains("13.0.4") && own.Contains("v2031616") && own.Contains("saves") && !own.Contains("OpenSmash") && os.Contains("OpenSmash"), "the message");
            Environment.SetEnvironmentVariable("SSBU_ARENA_OLD_GAMES", "1");
            Check(!GameUpdate.Refused("13.0.4") && GameUpdate.FileProblem("Smash [v1966080].nsp") == null, "SSBU_ARENA_OLD_GAMES=1: as before");
            Environment.SetEnvironmentVariable("SSBU_ARENA_OLD_GAMES", null);
        }
    }
}
