<h1 align="center">🚧 IN DEVELOPMENT, NOT READY!!!111 🚧</h1>

> [!CAUTION]
> **IN DEVELOPMENT, NOT READY!!!111** This is an unfinished PS Vita port of Holyland. There is no release to download.

<p align="center">
  <img width="700" alt="Holyland logo" src="docs/holyland.png" />
</p>

***

A native PS Vita port of King's Field: The Ancient City (*King's Field IV*), made from
[Holyland](https://github.com/verdite-project/holyland), the PC port, and the
[kfiv-decomp](https://github.com/Voicedrew11/kfiv-decomp) decompilation of the PlayStation 2 game.

This branch holds the Vita version only. For Windows, Linux and macOS, use
[Holyland](https://github.com/verdite-project/holyland) itself.

No game data is here. Building and playing need your own disc image.

## What works

- The game from the Vita's home screen, with the Vita's buttons, sticks and front screen
- Its own renderer for the Vita's graphics chip, at 4:3 or over the whole screen
- 30 or 60 frames a second (a title screen setting); busy places still slow down
- Saves in the Vita's own saved data, with a picture for each save point
- The movies and the sound
- The North American, European and Japanese discs, in any language the disc has

## Building

[VitaSDK](https://vitasdk.org) in `~/vitasdk`, CMake, Ninja and Python 3:

```sh
git submodule update --init
cmake --preset vita
cmake --build --preset vita     # out/vita/kf4.vpk
```

The Vita needs homebrew enabled, `ur0:data/libshacccg.suprx`, and the disc image at `ux0:data/holyland/kf4.iso`.
Everything else is in [docs/port/VITA.md](docs/port/VITA.md).
