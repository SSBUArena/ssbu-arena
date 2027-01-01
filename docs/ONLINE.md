<!-- Online play in SSBU Arena: how it works, how to play, and the settings behind it. -->
# Online play

SSBU Arena plays online through **our server**. **Online Ranked** goes through it from start to end, so your opponent never
learns your internet address. In **Online Rooms** the players connect directly when they can, which lowers the delay, and
through the server when they cannot; see [Direct rooms](#direct-rooms) for what that shows and how to turn it off. Fights use **rollback netcode**: each game runs the match locally and
only the players' inputs travel; a late input rolls the game back a few frames and replays them, instead of slowing
both players down.

## Play online

1. **Sign in in the launcher** with your Arena account ([create one](https://www.ssbuarena.com/signup)). Online play is
   on by default; it needs a signed-in player, whose player name is the one the other players see.
2. **Press Play.** The game joins our server of your region (UDP port 39010) as it starts. See
   [Server region](#server-region).
3. In the Arena menu choose **Online Rooms**: it opens the game's own Local Wireless rooms, played over the internet.
   - **Host:** create a room. When someone asks to join ("wants to join!"), accept.
   - **Guest:** find the room in the Rooms List and join it.
   - Both vote a stage and pick fighters; the room maker starts the match.
4. The **ping** of each player to the server is shown next to them in the match (green, yellow, red). It can be turned
   off in the launcher's settings or in the in-game Arena menu.

**Smash** (versus) stays a local fight: friends on the same PC and CPUs. **Online Ranked** finds you an opponent:
pick a fighter and a stage, the server pairs you with another player searching, and the match plays with rollback and
competitive rules; its result moves the elo of the fighter you played (the launcher's Leaderboard). **Battle Arena** is
coming: Arena lobbies with friends and invites ([roadmap](https://www.ssbuarena.com/project)).

## Direct rooms

In an online room every two players try to reach each other without the server in between. When it works, the delay is that
of the road between the two of you; when it does not (some routers and mobile lines), or when it stops in the middle of a
match, the server carries on and the match does not stop.

A direct connection means that **the other player's PC knows your internet address (IP)**, as in any game that connects its
players directly. If you do not want that, turn on **Always use the relay** (launcher: Settings > Online; also in the
in-game Arena menu): everything then goes through the server, and nobody receives your address. It is enough that one of
the two players has it on. Online Ranked never connects the players directly.

## Server region

There is one Arena server per region, all ours, with the same accounts and results: one account plays on all
of them.

| Region | Server |
|---|---|
| Europe | `eu-germany.ssbuarena.com` |
| NA East | `na-east.ssbuarena.com` |
| South America | `sa-brazil.ssbuarena.com` |

**Launcher > Settings > Online > Server region** (also in the in-game Arena settings; used from the next start of the
game):

- **Auto** (default): the launcher measures the ping to each server and uses the closest; the box shows the result, for
  example "Auto (Europe)". The last result is remembered, so nothing waits at the start; it is measured again in the
  background each time the launcher starts.
- **Europe** / **NA East** / **South America**: always that server. Auto never uses a server that does not answer.

**Players on different servers do not see each other**: Online Rooms and Online Ranked are per server. To play
with a friend, both pick the same region.

## Rollback in rooms

- A room's match is played with rollback when the room has **exactly 2 players** and both games have the rollback
  build (the setup makes it on every install). The room maker is player 1; fighters, colours, stage and rules are the
  room's, and each player keeps their own name-tag controls.
- The room's waiting stage, rooms with more than 2 players, and a player without the rollback build use the game's own
  online netcode, so everyone can still play together (a short message says so once).
- **Input delay** Auto (since 0.2.89 the only one: the launcher has no fixed input delay any more, and a fixed value saved
  before goes back to Auto) is chosen from the pings measured before the match, the slower ones too (the 90th
  percentile of the last round trips, RTT_p90): ceil((RTT_p90 / 2 + 3 ms) / 16.7 ms) - 1 frames, at least 2, at most 8, and 1
  frame on a home network (under 15 ms). For example 2 frames at 80 ms, 4 at 150 ms (0.2.80 gave one frame more). The rest of
  the trip is covered by rollback. Both players play the same delay: the larger of the two wishes (a match against 0.2.80
  is played at the 0.2.80 delay, one frame more).
- How rollback works, in plain words: [ssbuarena.com/rollback](https://www.ssbuarena.com/rollback).

## Requirements

- **Any supported game update**: 13.0.2, 13.0.4 and 13.0.5 play together (since 0.2.46; `SSBU_XVER=0` keeps a game to
  its own update; see [VERSIONS.md](VERSIONS.md)). Both players need the same SSBU Arena release family (0.2.46 or
  later) and the **same mods**. A hash of the loaded mods is part of the build id shown in the log (`[online] on`,
  `[online] mods`).
- Rooms of another mod set (or, with `SSBU_XVER=0`, another update) are listed but can't be joined: a box says why,
  for example "Different version" or "MISSING: <mod names>".
- The launcher keeps everyone on the latest release, so players who update normally match.

## Limits today

- Rollbacks of 3 or more frames take a little longer than one frame: at very high ping, or with frequent rollbacks,
  short hitches can be felt. Making replayed frames cheaper is in progress.
- Windows only.
- Tested mostly between two games through our server, with simulated ping and loss; please report how it feels.

## Privacy

The server sees your internet address (it has to, to send you the other player's packets) and the match traffic.
It gives your address to another player only for a [direct room](#direct-rooms), never when one of the two has **Always use
the relay** on, and never for Online Ranked. Its log names players by their player name and an address inside
the room only. See the [privacy policy](https://www.ssbuarena.com/privacy).

---

## Advanced: the settings behind it

The launcher sets these for you. Without the launcher (a build by hand, see [BUILDING.md](../BUILDING.md)) they are
environment variables or keys in `config\graphics.ini`; environment variables are read first.

| Variable / graphics.ini key | What it does |
|---|---|
| `SSBU_ONLINE=<host:port>` / `online_server` | The server to join (it wins over the region: nothing is measured). `off` (or `online_mode = off`): offline |
| `SSBU_ONLINE=arena` / `online_mode = arena` | The Arena server of the region below (a game started without the launcher) |
| `SSBU_ONLINE_REGION` / `online_region` | `auto` (default), `eu`, `na-east`, `sa`: the server region. The launcher and the game read the same key |
| `online_region_last` | Auto's last measured pick (`eu`, `na-east`, `sa`): what Auto starts with; written by the launcher and the game |
| `SSBU_ONLINE_REGION_PROBE=0` | Nothing is measured: Auto is Europe, as in 0.2.50 and older |
| `SSBU_ONLINE_SERVER` (launcher: also `online_server` in `launcher.ini`) | A server written by hand for the launcher: it wins over the region |
| `SSBU_ONLINE_NAME` / `online_name` | Your name in the room and in the server's log |
| `SSBU_ONLINE_CODE` / `online_code` | The server's pool of players; the launcher uses `public` |
| `SSBU_ONLINE_DIRECT=0/1` / `rooms_direct = off/on` | `off`: "Always use the relay", no direct connection between players in rooms. Without the key: `off` too, because the player was not told yet that the others see the address; the launcher's message, OpenSmash's Ranked card (`--settings-set rooms_relay`) and the in-game menu write it with the answer |
| `SSBU_ONLINE_TICKET` | The signed ticket of the player's account (the launcher asks for it at sign-in) |
| `SSBU_NET_PING=0/1` | The ping on screen in online matches |
| `SSBU_NET_PENALTY=game` | The game's own online penalty and its temporary bans ("unsporting behaviour or disconnected"), as the game has them (tests). Unset (the default): off, nobody is banned, whatever happened in a match; the game's penalty records are dropped as soon as they are written, with a `[net] penalty:` line in the log (`SSBU_NET_PENALTY_LOG=0`: none). `runtime/online_penalty.c`, the same change as OpenSmash's |
| `SSBU_NET_PENALTY_TEST=<n>[,<steps>[,<kind>]]` | Tests only: n penalty records of that kind (default 6, "disconnected") added once with the game's own code, that many steps of the scene manager (1800) into the game, then the log says what the game's own ban check and Arena's answer |
| `SSBU_RB_NET=net` | Rollback in 2-player rooms (needs the rollback build: `ssbu_game_r1.dll`, `nro_bin_eh_o2r1`) |
| `SSBU_ONLINE_PORT` | Local UDP port |
| `SSBU_ONLINE_LOG=0..3` | Log level (default 1) |
| `SSBU_RANKED_RULE_FORCE=0` | Ranked matches force only part of the rule, as 0.2.77. Default 1: the whole official ranked rule (`runtime/ranked_rule.h`) on every ranked match, whatever the saves hold |
| `SSBU_RANKED_RULE_HASH=0` | Ranked matches send no hash of the rule played with their result. Default 1 (the server compares it with the official one) |
| `SSBU_RANKED_SETS=1` / `ranked_sets = on` | Ranked is played as a best of three with stage strikes, on a lobby that has sets (another one plays single matches as before). The variable is read first. Default off: one match, as before, and nothing of it is sent |
| `ranked_guide = seen` | (written by the game, with Ranked's sets on) Ranked's tutorial was shown: it opens by itself once, over the Quickplay fighter select, and with ZL there at any time. Take the line out and it comes once more. `SSBU_SET_GUIDE=2`: with ZL alone, for scripted runs |
| (no setting) | With Ranked's sets on and a lobby that has it: Ranked's leaderboard over the same fighter select, with -. One list for each server region, that of `online_region`'s server first (Y: the others), one row a player: the best-rated fighter. The launcher's own Leaderboard page is another one and stays as it is |

The runtime still knows the other ways to connect it inherited from OpenSmash-Ultimate (`online_mode = lan`, `host`,
`join` with a room code). They connect the two games **directly**, which shows each player's internet address to the
other, so SSBU Arena does not use them; they are kept for testing on one network.

## Advanced: run a relay server

The SSBU Arena server (accounts, matchmaking with recorded results, replays) is not part of this repository since
2026-11-05: it runs only on our servers. It speaks the lobby protocol of OpenSmash-Ultimate's
[`tools/net/ssbu_lobby.py`](../tools/net/ssbu_lobby.py), which stays its description, plus the messages the game itself
sends and reads (`runtime/net_relay.c`, `runtime/rb_net.c`).

To play among friends or to test, host OpenSmash-Ultimate's lobby (Python 3, no dependencies, **relay only**):

```bash
python tools/net/ssbu_lobby.py --port 39010
```

Open that UDP port on the machine and in its provider's firewall, and point the launcher's server field at it. Test:
`tools/net/test_ssbu_lobby.py`.

## Credit

Online play adapts parts of SNO2207/WindowSmash's network code and lobby design, used with its author's permission;
the lobby protocol, the room code and the relay server are ours.
