# Xenon 2 in the browser (iPhone and iPad)

The same Amiga runtime as the Xbox build (`src/runtime`), as a web page:
WebAssembly, a canvas, Web Audio and touch controls. The page holds no game
code or data. The player picks their own files, which stay in their browser.

## Play

1. Open the page in Safari.
2. Game: choose your WHDLoad install: `Xenon2_v1.7_CDTV.lha` (or every file of
   its `data` folder), or a floppy version such as `Xenon2_v1.13_NTSC.lha`.
3. Music for the CDTV version, if wanted (the floppy ones have their own): the CDTV disc's `.cue` and `.bin` files, picked
   together, or `Xenon2Audio_v0.2b_BETA.lha`.
4. Start. A thumb sliding anywhere on the left half of the screen steers, the right side
   fires. A controller or a
   keyboard (arrows, Z or Space, X for the second button, Escape) works too.
   The ship starts with one of the game's own speed-ups (Ship: normal, fast or
   fastest in the Pause menu). Hits do no
   damage, lives and money are unlimited and the level scrolls back further than it did (out
   of dead ends), all unless turned off in the Pause menu.

The game draws 320 x 200 pixels. "Graphics: HD" shows them at four
times that size with edges smoothed by xBR (a shader, `js/screen.js`, or twice the size by `src/upscale.cpp` where there is no graphics chip); "Enhanced" (the
default) adds richer colours, soft shading and glow to that; "original" shows
the pixels as they are.

The page keeps the files in the browser, so the next visit opens on Start. "Choose level" (there and in the Pause
menu) starts a floppy version at any of its five levels. A floppy version goes straight to its first level.

From a host of your own, Share > Add to Home Screen gives a full-screen app
that also works offline.

## Build

```
python web/build.py
```

It needs Emscripten (`emcc`). Serve `web/dist` from any static host over
HTTPS. `build/web/single.html` is the page alone, without the Home Screen parts.

GitHub Pages serves this repository's `main` branch from its root, so the
built files are copied there: `cp web/dist/* .` after a build.

## How it differs from the Xbox build

- `src/interp.cpp` interprets the 68000 code from memory instead of running
  C++ recompiled from it, so no game code is in the build. It takes the same
  patches, from `config/xenon2.json`.
- The picture is the reference renderer's; the D3D playfield isn't used.
- `js/files.js` does the work of `tools/extract.py` and `tools/music.py`:
  LhA archives, relocating `X2`, cue sheets and 8SVX.

## Floppy versions

`src/whdload.cpp` is a small WHDLoad: the install's own slave loads the game
from its disk images, patches it and starts it, and its calls to WHDLoad are
answered here. `src/paula.cpp` plays the sound, as these versions' own sound
code runs. Tried with the slave's v1.13 on the NTSC release (Level 1). A
release whose files WHDLoad itself unpacks (`resload_Decrunch`) isn't
supported yet: the page says so.

## Tests

```
python web/build.py --generate
clang++ -std=c++20 -O1 -fno-strict-aliasing -Isrc -Iweb/src -Ibuild/web web/tests/cpu_test.cpp -o build/web/cpu_test
build/web/cpu_test <SingleStepTests/m68000>/v1/*.bin
python web/tests/demo.py build/web/demo
node web/tests/page_test.js build/web/demo build/web
```

`demo.py` makes a stand-in for the game (from `demo.s`), as the game itself
can't be here: the page test shows the page, chipset, hooks, sound and music
work, not that the game plays through.
