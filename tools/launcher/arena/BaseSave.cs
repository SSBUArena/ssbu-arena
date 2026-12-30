// SPDX-License-Identifier: GPL-3.0-or-later
// (0.2.10) Every base-game fighter is playable from the first start. Before the game starts (a match or the shader
// preparation), with the game closed:
//  - (make-save) no save yet: the launcher no longer ships a save of its own (until 0.2.87 an embedded base_save.zip, a save
//    the game had made on another PC). The GAME makes the player's save on this PC: Core.MakeSave starts it hidden once
//    (no window, no sound, no shader preparation, offline), waits until the game has committed its new save (Made below:
//    system_data.bin of the known layout and no commit in progress, runtime/nnfs.c journal), closes it, and then this
//    class changes only known fields of that save: the base-game fighters (Ensure), the first-start milestones
//    (FirstStart) and, with the complete save on, Complete. Nothing of a save is copied from anywhere: only offsets and values.
//  - a save of the known layout with a base-game fighter still locked: that fighter is unlocked, after a copy of the
//    save is kept in <saves>\save-backups\.
// The save layout (13.0.4 and 13.0.5 alike: system_data.bin of 0x5b4af8 bytes, format 0x1b at offset 4; no checksum, the
// game checks only the size and the header: save_research\SAVE_FORMAT.txt) after OpenSmash-Ultimate's tools/unlock_all.py:
// 8 bytes per fighter at FLAGS, indexed by its save_no (0 Mario ... 73 Mii Gunner; 74.. the DLC fighters, which the game
// unlocks itself from the add-on contents owned: never touched here), [0] 1 = selectable, [1..3] challenger state. Unlocked
// this way a fighter gets no "joined the battle" milestone (as a starter), so the next start shows no notices. A save of
// another layout, or one the game was committing (save.commit: finished at the game's next start), is left as it is.
// An existing save is never replaced: Make does nothing when system_data.bin is there.
using System;
using System.IO;
using System.Linq;

namespace Arena
{
    public static class BaseSave
    {
        public const int Size = 0x5B4AF8, Format = 0x1B, Flags = 0x53FF40, BaseFighters = 74;
        public static readonly int[] Starters = { 0, 1, 2, 3, 5, 6, 7, 8 };     // Mario, Donkey Kong, Link, Samus, Yoshi, Kirby, Fox, Pikachu

        public static string SaveFile(string saves) => Path.Combine(saves, @"save\save_data\system_data.bin");

        /// <summary>(make-save) the player has a save (of any layout): it is never replaced</summary>
        public static bool Exists(string saves) => File.Exists(SaveFile(saves));

        /// <summary>(make-save) the game has committed a save of the known layout and no commit is in progress (runtime/nnfs.c: the
        /// marker save.commit is there from the decision of a commit until its files are in place)</summary>
        public static bool Made(string saves)
        {
            try
            {
                if (File.Exists(Path.Combine(saves, "save.commit"))) return false;
                var fi = new FileInfo(SaveFile(saves));
                if (!fi.Exists || fi.Length != Size) return false;
                var head = new byte[8];
                using (var f = new FileStream(fi.FullName, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                    if (f.Read(head, 0, 8) != 8) return false;
                return BitConverter.ToInt32(head, 0) == Size && BitConverter.ToInt32(head, 4) == Format;
            }
            catch { return false; }
        }

        /// <summary>(make-save) the save folder can be made and written (null), else what the player is told: the game could not keep a
        /// save there either, so PLAY stops with this instead of a game that loses its save</summary>
        public static string Writable(string saves)
        {
            string probe = null;
            try
            {
                Directory.CreateDirectory(saves);
                probe = Path.Combine(saves, ".write_test_" + System.Diagnostics.Process.GetCurrentProcess().Id);
                File.WriteAllText(probe, "x");
                File.Delete(probe);
                return null;
            }
            catch (Exception e)
            {
                try { if (probe != null && File.Exists(probe)) File.Delete(probe); } catch { }
                return "The save folder " + saves + " cannot be written (" + e.Message + "). Check that this folder is not read-only and that an " +
                       "antivirus (Windows Security's Controlled folder access) does not block it, or install the game in a folder of your own, then press PLAY again.";
            }
        }

        /// <summary>(make-save) how long the game may take to make the save: 4 minutes; SSBU_ARENA_MAKESAVE_S=&lt;seconds&gt; (tests: a short one)</summary>
        public static TimeSpan MakeLimit(string env)
        {
            int s;
            return !string.IsNullOrWhiteSpace(env) && int.TryParse(env.Trim(), out s) && s > 0 ? TimeSpan.FromSeconds(s) : TimeSpan.FromMinutes(4);
        }

        // (make-save) the milestones ("Traguardi", dated records of 8 bytes at Milestones, a "reached" bit each at MilestonesReached:
        // see Complete) the game records on a first start and once every base-game fighter is unlocked: record 0 (the first
        // start, written when the title is passed) and records 2..65 (written together at the next start after the fighters were
        // unlocked: seen 2026-10-29 when the old base save was made, "how" 4). Written as the game writes them (dated now, how 4,
        // bit 63) with their bits, only where missing, so a save the game has just made has no milestone left to announce. The
        // rewards the game gives with them (some gold, hammers, one spirit) are not given.
        static readonly int[] FirstStartMilestones = new[] { 0 }.Concat(Enumerable.Range(2, 64)).ToArray();

        /// <summary>the dated record the game writes for a milestone (bits 0-11 year, 12-15 month, 16-20 day, 21-25 hour, 26-31
        /// minute, 32-37 second, 48-55 how, 63 set)</summary>
        public static ulong MilestoneRecord(DateTime t, int how) =>
            (ulong)t.Year | (ulong)t.Month << 12 | (ulong)t.Day << 16 | (ulong)t.Hour << 21 | (ulong)t.Minute << 26 | (ulong)t.Second << 32 | (ulong)how << 48 | 1UL << 63;

        /// <summary>(make-save) the first-start milestones in d (see above); how many were written</summary>
        public static int FirstStartIn(byte[] d, DateTime now)
        {
            ulong rec = MilestoneRecord(now, 4);
            int n = 0;
            foreach (int m in FirstStartMilestones)
            {
                bool reached = (d[MilestonesReached + m / 8] >> (m % 8) & 1) != 0, has = BitConverter.ToUInt64(d, Milestones + 8 * m) != 0;
                if (reached && has) continue;
                if (!has) Array.Copy(BitConverter.GetBytes(rec), 0, d, Milestones + 8 * m, 8);
                d[MilestonesReached + m / 8] |= (byte)(1 << (m % 8));
                n++;
            }
            return n;
        }

        /// <summary>(make-save) FirstStartIn on the save the game has just made (Core.MakeSave only); what was done, for the log</summary>
        public static string FirstStart(string saves)
        {
            try
            {
                if (!Made(saves)) return "";
                string file = SaveFile(saves);
                byte[] d = File.ReadAllBytes(file);
                int n = FirstStartIn(d, DateTime.Now);
                if (n == 0) return "";
                Write(file, d);
                return "made save: " + n + " first-start milestones marked as already shown";
            }
            catch (Exception e) { return "made save: " + e.Message; }
        }

        /// <summary>the base-game fighters still locked in d unlocked; null = not a save to touch (a starter not selectable, or an
        /// unknown state), else the save_no unlocked</summary>
        public static System.Collections.Generic.List<int> UnlockIn(byte[] d)
        {
            if (d.Length != Size || BitConverter.ToInt32(d, 0) != Size || BitConverter.ToInt32(d, 4) != Format) return null;
            if (Starters.Any(n => d[Flags + 8 * n] != 1) || Enumerable.Range(0, BaseFighters).Any(n => d[Flags + 8 * n] > 1)) return null;
            var locked = Enumerable.Range(0, BaseFighters).Where(n => d[Flags + 8 * n] == 0).ToList();
            foreach (int n in locked)
            {
                d[Flags + 8 * n] = 1;
                d[Flags + 8 * n + 1] = d[Flags + 8 * n + 2] = d[Flags + 8 * n + 3] = 0;
            }
            return locked;
        }

        // (0.2.95) Options > Online: the game opens this page by itself the first time a save goes online (Rooms or Ranked), and goes
        // on only once it was saved, so the first online game of a new save stopped at a page nobody had asked for. What the page's
        // Save writes when nothing was changed on it, found 2026-12-30 by comparing two saves before and after it: the options'
        // block (after the profile icon: colour, taunt messages, the other settings) and two marks. Written only over the exact
        // values of a save the game has just made: options chosen by the player are never touched. SSBU_ARENA_ONLINE_OPTIONS=0: off.
        public const int OnlineOptions = 0x424082;
        public static readonly int[] OnlineOptionsMarks = { 0x482964, 0x55EBE4 };
        static readonly byte[] OnlineOptionsNew = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0 },
                               OnlineOptionsSaved = { 9, 0, 5, 0x24, 0x2E, 0x16, 0x3F, 0x4F, 0x30, 0x42, 1, 0, 0, 1, 0, 0 };

        /// <summary>the page's own values and marks in a save where it was never saved; whether they were written</summary>
        public static bool OnlineOptionsIn(byte[] d)
        {
            if (Environment.GetEnvironmentVariable("SSBU_ARENA_ONLINE_OPTIONS") == "0") return false;
            if (OnlineOptionsMarks.Any(o => d[o] != 0) || !d.Skip(OnlineOptions).Take(16).SequenceEqual(OnlineOptionsNew)) return false;
            OnlineOptionsSaved.CopyTo(d, OnlineOptions);
            foreach (int o in OnlineOptionsMarks) d[o] = 1;
            return true;
        }

        static void Write(string file, byte[] d)
        {
            string tmp = file + ".tmp";
            File.WriteAllBytes(tmp, d);
            File.Copy(tmp, file, true);
            File.Delete(tmp);
        }

        /// <summary>what was done, for the log ("" = nothing)</summary>
        public static string Ensure(string saves)
        {
            try
            {
                if (File.Exists(Path.Combine(saves, "save.commit"))) return "";      // the game finishes that save at its next start
                string dir = Path.Combine(saves, @"save\save_data"), file = Path.Combine(dir, "system_data.bin");
                if (!File.Exists(file)) return "";      // (make-save) no save yet: Core.MakeSave has the game make it first
                byte[] d = File.ReadAllBytes(file);
                var locked = UnlockIn(d);
                bool online = locked != null && OnlineOptionsIn(d);
                if (locked == null || locked.Count == 0 && !online) return "";
                string backups = Path.Combine(saves, "save-backups");
                Directory.CreateDirectory(backups);
                File.Copy(file, Path.Combine(backups, "system_data.bin.before-unlock-" + DateTime.Now.ToString("yyyyMMdd-HHmmss")), true);
                Write(file, d);
                return (locked.Count > 0 ? locked.Count + " base-game fighters unlocked" : "") + (locked.Count > 0 && online ? ", " : "") +
                       (online ? "the online options' first page answered" : "") + " in the save (a copy of it is in save-backups)";
            }
            catch (Exception e) { return "base save: " + e.Message; }
        }

        // (complete save) "the game finished": what the game gives along the way already given and already shown, so after a
        // match or at the start it has nothing new to announce (no challenge completed, no panel of the Challenges board
        // to reveal, no reward). Only the game's progress fields change; the player's own data (name tags, controls,
        // settings, records, replays, Mii fighters, profile icon, gold and the other counts) is never touched. Found
        // 2026-11-10 in 13.0.4's code (the save's accessor table 0x7105313510; tools/save/complete_save_masks.py makes
        // the masks from the game's own lists):
        //  - Challenges (the board "clear_getter", 124 panels): the bit array at CHALLENGES (u32 words), 3 bits per
        //    challenge by its save_no: +0 cleared (written where the game checks the condition, 0x7101777d0c), +1 shown
        //    (the board revealed its panel and gave the reward: 0x7101a8c214), +2 a mark the board shows on a panel not cleared
        //    yet (set with a hammer, 0x7101a8f028; left as it is). Cleared and shown: no "Challenge complete!", no
        //    reveal, no reward to give; the board reads 124/124 (seen in the game, 2026-11-10).
        //  - Music: owned at BGM_OWNED (1309 bits by ui_bgm_db save_no, the game's subfield 0x10 of the unlock flags at
        //    +0x20) and the same list at BGM_KNOWN (+0x5b45dc, a fresh save holds the same bits: a song owned but not
        //    there is new); every base-game song, not the DLC ones (the game sets those from the add-on contents).
        //  - Mii Fighter outfits: hats at HATS (+0x20, ui_mii_hat_db), bodies at BODIES (+0x54, ui_mii_body_db), the
        //    ones not sold as paid add-ons.
        //  - Movies of the Vault: MOVIES (+0x30c, ui_movie_db, 9).
        //  - The "how to play" pages a mode shows the first time it is opened: HELP (+0x310, subfield 0x22, 60 pages,
        //    the list whose rows name howtoplay_*.html): marked as already read.
        //  - Milestones ("Traguardi", dated records of 8 bytes at MILESTONES, as the fighters' at +0x54fea8: bits 0-11
        //    year, 12-15 month, 16-20 day, 21-25 hour, 26-31 minute, 32-37 second, 48-55 how, 63 set): the two the game
        //    adds itself for the Challenges board's panels ("50 panels unlocked" ...), records 133 and 134, written as
        //    the game writes them (how 2, dated now) when missing, and their bits in the "reached" list at
        //    MILESTONES_REACHED (+0x5506a8, a bit per record: what the game checks before announcing one); without
        //    them the next start announces them (seen with the launcher, 2026-11-10).
        //  - Fighters: Ensure above (base-game ones).
        // A copy of the save is kept in <saves>\save-backups first (before-complete-<time>). Spirits are not given (their
        // collection is a separate structure, +0x43471c, not studied): the game gives none after a match anyway. The
        // add-on contents (DLC) are left to the game: at the first start with new add-on contents it unlocks their
        // fighters, stages, songs and Mii outfits itself and announces them once (X skips them all).
        public const int Challenges = 0x555BB8, ChallengeCount = 124, BgmOwned = 0x1D0, BgmKnown = 0x5B45DC, Hats = 0x20, Bodies = 0x54, Movies = 0x30C, Help = 0x310, Milestones = 0x54FED8, MilestonesReached = 0x5506A8;
        static readonly int[] BoardMilestones = { 133, 134 };
        const string BgmMask =
            "ffffffffdfffff7cfdfeffebffbfffffbfcbdf8984df7ffffffffffffffffdfffffffffffffffbfffffffffffffffbffffffffffffffa3ea3ff8fefff9ffffffffff0100000000000000" +
            "b0ffbafffeff0b3effff7f00ffffffffffffffffff01b0fffffffff3ff0f8e0ffef7fbe5bfaaaaaaaaaaaaca377f1d53eaff679ce37fffbeefffe5fe25f8f7dfff03";
        const string HatsMask = "ffffffffffffffffff7f", BodiesMask = "ffffffffffffffffffffffff", MoviesMask = "ff01", HelpMask = "ffffffffffffff0f";

        static byte[] Hex(string h) { var b = new byte[h.Length / 2]; for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(h.Substring(2 * i, 2), 16); return b; }

        /// <summary>sets the bits of mask at off; how many were not set</summary>
        static int Or(byte[] d, int off, byte[] mask)
        {
            int n = 0;
            for (int i = 0; i < mask.Length; i++)
            {
                int add = mask[i] & ~d[off + i];
                if (add == 0) continue;
                for (int b = add; b != 0; b &= b - 1) n++;
                d[off + i] |= (byte)add;
            }
            return n;
        }

        /// <summary>(complete save) everything given and shown, see above; what was done, for the log ("" = nothing)</summary>
        public static string Complete(string saves)
        {
            try
            {
                if (File.Exists(Path.Combine(saves, "save.commit"))) return "";
                string file = Path.Combine(saves, @"save\save_data\system_data.bin");
                if (!File.Exists(file)) return "";
                byte[] d = File.ReadAllBytes(file);
                if (d.Length != Size || BitConverter.ToInt32(d, 0) != Size || BitConverter.ToInt32(d, 4) != Format) return "";
                Func<int, bool> bit = b => (d[Challenges + b / 8] >> (b % 8) & 1) != 0;
                int challenges = Enumerable.Range(0, ChallengeCount).Count(k => !bit(3 * k) || !bit(3 * k + 1));
                var ch = new byte[(ChallengeCount * 3 + 7) / 8];
                for (int k = 0; k < ChallengeCount; k++) { ch[3 * k / 8] |= (byte)(1 << (3 * k % 8)); ch[(3 * k + 1) / 8] |= (byte)(1 << ((3 * k + 1) % 8)); }
                Or(d, Challenges, ch);
                byte[] bgm = Hex(BgmMask);
                int songs = Or(d, BgmOwned, bgm);
                int heard = Or(d, BgmKnown, bgm), outfits = Or(d, Hats, Hex(HatsMask)) + Or(d, Bodies, Hex(BodiesMask)), movies = Or(d, Movies, Hex(MoviesMask)), help = Or(d, Help, Hex(HelpMask));
                var t = DateTime.Now;
                ulong rec = (ulong)t.Year | (ulong)t.Month << 12 | (ulong)t.Day << 16 | (ulong)t.Hour << 21 | (ulong)t.Minute << 26 | (ulong)t.Second << 32 | 2UL << 48 | 1UL << 63;
                int milestones = 0;
                foreach (int m in BoardMilestones)
                {
                    bool reached = (d[MilestonesReached + m / 8] >> (m % 8) & 1) != 0;
                    if (reached && BitConverter.ToUInt64(d, Milestones + 8 * m) != 0) continue;
                    if (BitConverter.ToUInt64(d, Milestones + 8 * m) == 0) Array.Copy(BitConverter.GetBytes(rec), 0, d, Milestones + 8 * m, 8);
                    d[MilestonesReached + m / 8] |= (byte)(1 << (m % 8));
                    milestones++;
                }
                if (challenges + songs + heard + outfits + movies + help + milestones == 0) return "";
                string backups = Path.Combine(saves, "save-backups");
                Directory.CreateDirectory(backups);
                File.Copy(file, Path.Combine(backups, "system_data.bin.before-complete-" + DateTime.Now.ToString("yyyyMMdd-HHmmss")), true);
                string tmp = file + ".tmp";
                File.WriteAllBytes(tmp, d);
                File.Copy(tmp, file, true);
                File.Delete(tmp);
                return string.Format("complete save: {0} challenges cleared, {1} songs given ({2} marked known), {3} Mii outfits, {4} movies, {5} help pages read, {6} milestones (a copy of the save is in save-backups)",
                                     challenges, songs, heard, outfits, movies, help, milestones);
            }
            catch (Exception e) { return "complete save: " + e.Message; }
        }
    }
}
