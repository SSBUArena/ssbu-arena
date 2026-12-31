"""One number for the game's simulation, the same on Windows, Linux and macOS: games with the same number play together online.

The game code (game_code.py) says how a game was built, and the three systems build it with other settings: by it alone they would
never meet. Here is which builds are PROVEN to count alike: the same fights with fixed pads (tools/dev/padfight.py), every frame
equal on the systems named below. Only those carry the number. A build whose sources or settings are not exactly these keeps the
long code and plays with its equals only: a change nobody proved cannot reach an online match by being forgotten.

Written by   python tools/lifter/game_code.py freeze [--raise] windows=<code> linux=<code> macos=<code>
with the codes of the "game code:" lines of the very games that played the proof. --raise: the simulation is another one than the
number before stood for (its games and the new ones must not meet). Without it: the same fights came out equal to the old version's."""
VERSION = 1
PROVEN = {'exe': '5e8686d8', 'dll': '27cbcf16', 'settings': {'windows': 'f230', 'linux': 'f230', 'macos': '23c4'}}       # {'exe': 8 hex, 'dll': 8 hex, 'settings': {'windows': 4 hex, 'linux': 4 hex, 'macos': 4 hex}}; {}: none yet
