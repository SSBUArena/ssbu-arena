/* The fighters' names and the game's names for them (ui_chara_<key>), by the number the set's pages and the lobby's records use: the
 * game's save_no in ui_chara_db, not the fighter kind (16 Ice Climbers, 29 Mr. Game & Watch, 37 Pokemon Trainer). Plain tables
 * and look-ups, all static: net_set_steps.c and the pages include it. */
#pragma once
#include <string.h>

static const char *const SET_FIGHTER_NAMES[] = {
    "Mario", "Donkey Kong", "Link", "Samus", "Dark Samus", "Yoshi", "Kirby", "Fox", "Pikachu", "Luigi",
    "Ness", "Captain Falcon", "Jigglypuff", "Peach", "Daisy", "Bowser", "Ice Climbers", "Sheik", "Zelda", "Dr. Mario",
    "Pichu", "Falco", "Marth", "Lucina", "Young Link", "Ganondorf", "Mewtwo", "Roy", "Chrom", "Mr. Game & Watch",
    "Meta Knight", "Pit", "Dark Pit", "Zero Suit Samus", "Wario", "Snake", "Ike", "Pokemon Trainer", "Diddy Kong", "Lucas",
    "Sonic", "King Dedede", "Olimar", "Lucario", "R.O.B.", "Toon Link", "Wolf", "Villager", "Mega Man", "Wii Fit Trainer",
    "Rosalina & Luma", "Little Mac", "Greninja", "Palutena", "Pac-Man", "Robin", "Shulk", "Bowser Jr.", "Duck Hunt", "Ryu",
    "Ken", "Cloud", "Corrin", "Bayonetta", "Richter", "Inkling", "Ridley", "King K. Rool", "Simon", "Isabelle",
    "Incineroar", "Mii Brawler", "Mii Swordfighter", "Mii Gunner", "Piranha Plant", "Joker", "Hero", "Banjo & Kazooie", "Terry", "Byleth",
    "Min Min", "Steve", "Sephiroth", "Pyra & Mythra", "Kazuya", "Sora"};
static const char *const SET_FIGHTER_KEYS[] = {
    "mario", "donkey", "link", "samus", "samusd", "yoshi", "kirby", "fox", "pikachu", "luigi",
    "ness", "captain", "purin", "peach", "daisy", "koopa", "ice_climber", "sheik", "zelda", "mariod",
    "pichu", "falco", "marth", "lucina", "younglink", "ganon", "mewtwo", "roy", "chrom", "gamewatch",
    "metaknight", "pit", "pitb", "szerosuit", "wario", "snake", "ike", "ptrainer", "diddy", "lucas",
    "sonic", "dedede", "pikmin", "lucario", "robot", "toonlink", "wolf", "murabito", "rockman", "wiifit",
    "rosetta", "littlemac", "gekkouga", "palutena", "pacman", "reflet", "shulk", "koopajr", "duckhunt", "ryu",
    "ken", "cloud", "kamui", "bayonetta", "richter", "inkling", "ridley", "krool", "simon", "shizue",
    "gaogaen", "miifighter", "miiswordsman", "miigunner", "packun", "jack", "brave", "buddy", "dolly", "master",
    "tantan", "pickel", "edge", "element", "demon", "trail"};
/* A fighter's other parts: the Ice Climbers, the Pokemon Trainer's three, Pyra and Mythra (flame_first and light_first, with no
 * "e", are the ids a match's records really hold) */
static const struct { const char *key; int kind; } SET_FIGHTER_PARTS[] = {
    {"popo", 16}, {"nana", 16}, {"pzenigame", 37}, {"pfushigisou", 37}, {"plizardon", 37}, {"ptrainer_low", 37},
    {"eflame", 83}, {"elight", 83}, {"eflame_first", 83}, {"eflame_only", 83}, {"elight_first", 83}, {"elight_only", 83},
    {"flame_first", 83}, {"light_first", 83}};
enum { SET_FIGHTERS = sizeof SET_FIGHTER_KEYS / sizeof *SET_FIGHTER_KEYS, SET_FIGHTER_NPARTS = sizeof SET_FIGHTER_PARTS / sizeof *SET_FIGHTER_PARTS };

static inline const char *discord_fighter_name(int number) { return number >= 0 && number < SET_FIGHTERS ? SET_FIGHTER_NAMES[number] : NULL; }
static inline const char *discord_fighter_key(int number) { return number >= 0 && number < SET_FIGHTERS ? SET_FIGHTER_KEYS[number] : NULL; }
static inline const char *discord_fighter_key_at(int i) {   /* all of them, the parts after the fighters; NULL: no more */
    if (i >= 0 && i < SET_FIGHTERS) return SET_FIGHTER_KEYS[i];
    return i >= SET_FIGHTERS && i < SET_FIGHTERS + SET_FIGHTER_NPARTS ? SET_FIGHTER_PARTS[i - SET_FIGHTERS].key : NULL;
}
static inline int discord_fighter_of_key(const char *key) {   /* -1: none */
    if (!key) return -1;
    for (int i = 0; i < SET_FIGHTERS; i++) if (!strcmp(SET_FIGHTER_KEYS[i], key)) return i;
    for (int i = 0; i < SET_FIGHTER_NPARTS; i++) if (!strcmp(SET_FIGHTER_PARTS[i].key, key)) return SET_FIGHTER_PARTS[i].kind;
    return -1;
}
