# B2DZ golden vectors (DURUM-CEKIRDEK)

`vectors.txt` holds, as hex text (the repository takes no binary files), `full_R` (a full container, point R) and
`delta_J` (a delta against the full one's state, point J, with an app blob and the H-265 "cart save blank" flag), built
by `app_tests` from **synthetic** bytes (a 64 KiB pattern, `synth_state` in `tests/app_tests/test_durum_box.cpp`): no
ROM, no console state, no player data. `base_state_sha256` / `j_state_sha256` are the raw states' hashes.

- `app_tests durum_box_golden_vectors` rebuilds both and wants them byte for byte (zstd v1.5.7, level 3), then opens
  them with the C++ reader.
- `python3 -I tools/durum/b2dz.py golden app20/tests/golden/durum` opens them with the independent Python reader
  (`compression.zstd`, the delta through the base as a raw prefix).
- Regenerate only when the layout version changes: `BLT2_DURUM_GOLDEN_WRITE=<this dir> ./app_tests durum_box_golden`.

Layout: `docs/v36/DURUM-CEKIRDEK.md` §3.
