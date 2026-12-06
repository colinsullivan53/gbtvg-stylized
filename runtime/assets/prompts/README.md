# Button prompt icons

These icons replace the Wii Remote and Nunchuk glyphs in the game text when you play with a keyboard or a gamepad.
`make_prompts.py` draws all of them. They contain no official art, logos or marks.
The key labels use DejaVu Sans Bold. Its licence permits this use.

There is no Wii set. The runtime copies the Wii glyphs from the disc at run time.

## Folders

| Folder | Content |
|---|---|
| `km/160/` | Keyboard keys (one file for each key name in `input_bindings.txt`), mouse buttons, WASD |
| `xbox/160/` | Xbox-style pad: A/B/X/Y, LB/RB, LT/RT, sticks, D-pad, Menu, View |
| `ps/160/` | PlayStation-style pad: cross/circle/square/triangle, L1/R1, L2/R2, sticks, D-pad, Options, Create, touch pad |
| `common/160/` | Icons that are the same for all devices (the revive marker) |

The icons are 160 px high, one cell of the game's button atlas. They are RGBA PNG with a transparent background.
The orange fill shows the part to press or move.

## Make the icons again

```sh
python3 -B make_prompts.py OUTDIR
```

It needs Pillow and `/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf`.
It also writes a 32 px set and three atlas previews. The runtime does not use them.
