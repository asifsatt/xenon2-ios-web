# Xenon 2 in the browser (iPhone and iPad)

The same Amiga runtime as the Xbox build (`src/runtime`), as a web page:
WebAssembly, a canvas, Web Audio and touch controls. The page holds no game
code or data. The player picks their own files, which stay in their browser.

## Play

1. Open the page in Safari.
2. Game: choose `Xenon2_v1.7_CDTV.lha` (or every file of its `data` folder).
3. Music, if wanted: the CDTV disc's `.cue` and `.bin` files, picked
   together, or `Xenon2Audio_v0.2b_BETA.lha`.
4. Play. The left side is the stick; A is fire, B the second button. A
   controller or a keyboard (arrows, Z or Space, X, Escape) works too.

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
