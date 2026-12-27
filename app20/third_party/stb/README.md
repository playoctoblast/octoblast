# stb_image.h (vendored for app20 ui/, track B)

PNG decoding of `assets/background.png` inside `ui::init` (no SDL_image on the Switch portlibs, no new library).

| | |
|---|---|
| repository | https://github.com/nothings/stb (official; the project has no release tags) |
| pinned commit | `013ac3beddff3dbffafd5177e7972067cd2b5083` (2024-05-31, the last commit that touched `stb_image.h`; identical bytes at `a7d4c2175630e1ea5b6f8dd00ab96fed0b97b96d`, HEAD on 2026-10-20) |
| version | stb_image v2.30 |
| file sha256 | `594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3` |
| licence | public domain (Unlicense) or MIT, at the end of the header itself |

Copied unmodified. It is compiled once, in `ui/texture.cpp`, with `STBI_ONLY_PNG` and `STBI_NO_STDIO` (the file is read
with `std::ifstream` from the assets folder at `ui::init`). Fetch again with:

```sh
git init -q stb && cd stb && git remote add origin https://github.com/nothings/stb
git fetch -q --depth 1 --filter=blob:none origin 013ac3beddff3dbffafd5177e7972067cd2b5083
git sparse-checkout set --no-cone /stb_image.h && git checkout -q FETCH_HEAD && sha256sum stb_image.h
```
