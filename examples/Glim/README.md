# GLIM

A block-conjuring puzzle platformer for the 48K Spectrum, written in Bright. Take the ember key, reach the gate.

| | |
|---|---|
| O P | walk |
| Q | jump; under a brick, cracks it and then breaks it |
| A | duck; with M, conjure one block lower |
| M or Space | conjure a brick in front, or remove one |
| V or N | throw a flame (uses oil) |
| H | hold |
| T | give up the room (costs a life) |

Kempston works too: press 2 on the title screen. Start with 0 or Enter.

Ten rooms, then the ending, and the tower starts again. After a game over, C on the title screen continues from the
furthest room reached, with a new score. A star hidden in a brick leads to the bonus room before the next one; dying
or running out of time there costs no life, but you go straight on to the next room. A bell lets a pixie out of the gate: catch three for a life.

- `glim.bri`: the game. `rooms.bri`: the rooms, as text. `art.bri`: all graphics and the font, as text
- `./build.sh`: makes `glim.z80` and `glim.tap`. Build the compiler first
- `tools/prove.sh`: check that every room can be finished, and save the winning keys in `tools/routes.txt` (about 8 minutes)
- `tools/playthrough.py`: play those routes from the title to the ending; also checks the star, dying and continuing
- `tools/enemies.py model.py`: check every move of every enemy against the reference model of the original game

To add a room, draw it in `rooms.bri` before the bonus room, give it a name and raise `ROOMS`.

The memory map is the `memory` block at the top of `glim.bri`; `./build.sh --report` prints what ended up where.
