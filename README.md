# Midna's Advice

A mod for [Dusklight](https://github.com/TwilitRealm/dusklight) that adds "Ask for advice" to Midna's menu.

Midna gives a hint for the room you're in and what you've done so far. Ask again in the same spot and she gets more
specific. Every dungeon is covered, plus the prison escape at the start of the game. Everywhere else, talking to her
works as usual. The advice is in English.

**Spoilers:** her lines mention story events up to the dungeon you're in.

## Install

Copy `midna_advice.dusk` into the game's mods folder:

- Windows: `%APPDATA%\TwilitRealm\Dusklight\mods`
- Linux: `~/.local/share/TwilitRealm/Dusklight/mods`
- macOS: `~/Library/Application Support/TwilitRealm/Dusklight/mods`

## Build

```sh
cmake -B build
cmake --build build
```

The result is `build/mods/midna_advice.dusk`, for your own platform only. The GitHub Actions workflow builds a bundle
for all platforms (artifact `mod-combined`), and pushing a tag creates a release with it.

## Advice files

The text is in `mods/midna_advice/res/advice/`, one file per dungeon. The first block that matches is shown.

```
[D_MN05 22 !sw:71]
First hint.

A blank line starts a new text box.
---
Three dashes start the next, more detailed hint.
```

A header is `[STAGE ROOM conditions...]`, where `*` means any stage or room and `!` negates a condition:

| Condition | True when |
|---|---|
| `sw:N` | switch N is on |
| `flag:NAME` | the story flag is set (names as in Dusklight's save editor) |
| `has:ITEM` / `got:ITEM` | Link owns the item now / has ever had it |
| `y>N` / `y<N` | Link is above / below that height |
| `layer:N` | the game loaded layer N of the room |
| `alive:NAME` / `alive:NAME@X,Z` | that actor is in the room / and started near that spot |
| `wolf`, `senses` | Link is a wolf / his senses are on |
| `swarmed` | ghost rats are clinging to Link |
| `fairy_here`, `fairy_missed`, `fairy_healed` | a fairy is here / got away / healed Link |
| `bottle`, `empty_bottle` | Link has a bottle / an empty one |
| `rally_won` | Link has won a rally in the fight that has one |

Adding `loop` to the header makes the hints start over after the last one. Otherwise the last one repeats.
`{PLAYER}` is Link's name, and `[A] [B] [L] [R] [X] [Y] [Z]` show button icons. Each paragraph has to fit one text box
(4 lines of 34 characters); `tools/check_advice.cpp` checks that.

## Credits

Built from the [Dusklight mod template](https://github.com/TwilitRealm/mod-template). Made with the help of AI tools
(code and dialogue). This is a fan project, not affiliated with or endorsed by Nintendo.
