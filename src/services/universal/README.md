# UNIVERSAL PROJECT LOADING

hdslaveOS-SP16 opens projects saved by other SP-16 apps. This folder holds all of it, so it can be updated on its own
whenever one of those apps changes.

| App | Its projects | Read by |
| --- | --- | --- |
| [freesp16](https://github.com/freesp16/freesp16) | `.sixteen` bundles in its data folder on the stick, and SAVE TO USB's `freesp16-projects/` | `sources/Freesp16.cpp`, `sources/Freesp16Family.cpp` |
| [LiveSP16](https://github.com/labestiaroot/livesp16) (labestiaroot) | `.sixteen` bundles in its data folder | `sources/LiveSp16.cpp`, `sources/Freesp16Family.cpp` |
| SP-16 APP (tristantinus) | stock `.prj` files with its extras inline and in `<name>.prj.sp16x` | `sp16app/TristanSidecar.cpp`, called by the stock importer in `services/interop/sp16` |

Only SP-16 APP's own-design features are read, ported with its author's permission.

`upstreams.tsv` pins the revision of each app that its rules were last checked against.

## What the user sees

OPEN lists the other apps' projects next to this app's, with the app's name as the badge (FREESP16, LIVESP16). Opening
one copies it into this app's Projects folder as a new project, converts the copy and opens it. The other app's bundle
is never written. The copy's `source/universal-import.txt` lists what was lost, what was approximated and what is kept
differently. The log gets a one-line summary.

## How a bundle is read

- **The writer mark.** Every manifest entry this app writes carries entry keys 5 (`"hdslaveOS-SP16"`) and 6 (the mark's
  revision). An entry without the mark was written by another app, or by this app before the mark existed. A save
  rewrites every unmarked part, so after one save the whole bundle is this app's.
- **Who wrote each unmarked part** (`Adapter.cpp`, `Detect.cpp`):
  1. The folder it was found in decides (`Sources.cpp`, `sourceFolders()`).
  2. Otherwise, if any part is marked, the unmarked ones came from the same bundle family and are read by their own
     shapes.
  3. Otherwise each part's content decides. A shape only freesp16 or LiveSP16 writes marks it as theirs. A member only
     this app writes marks it as this app's. A part that shows neither follows the others.
- **Converting.** The store's `ChunkAdapter` hook (`services/store/Bundle.h`) runs only when some part is unmarked.
  - `convert()` rewrites the raw CBOR tree before it is decoded: tags whose meaning differs, and values the model
    would drop.
  - `finish()` applies each app's laws to the decoded project: envelope times, LFO rate, effects that differ.
  - Each part gets its own report, and the reports are merged in part order, so the same bundle always gives the same
    report.

The laws and tag numbers of each app are in the header comment of its rules file. Read that before changing it.

## Files

| File | What it holds |
| --- | --- |
| `Universal.h` / `.cpp` | the public API (`OpenAdapter`, `importBundle`, `otherAppProjects`, `Report`) and the import |
| `Adapter.cpp` | which app wrote each part, and the dispatch to that app's rules |
| `Detect.cpp` | the shapes that only this app writes |
| `Sources.h` / `.cpp` | the other apps' folders and the per-app dispatch |
| `RawTree.h` | helpers for raw CBOR trees, with tags taken from this app's own model fields |
| `sources/<App>.cpp` | one app's tags and laws; `Freesp16Family.cpp` holds what freesp16 and LiveSP16 share |
| `sp16app/` | SP-16 APP's extras on the stock project tree |
| `upstreams.tsv` | each app's rules files, its source, its pinned revision and the paths of it that define its format |

The tests are `tests/unit/universal/` (target `tests_universal`), the OPEN case in
`tests/unit/app/test_frame_project.cpp` and the ctest `universal: upstreams table`. Their foreign bundles are written
the way the other app writes them: its tags, and no writer mark.

## When another app changes

Run the drift check from the checkout's root. `--fetch` adds a missing remote fetch-only, with push disabled.

```sh
tools/universal-drift.py --fetch
```

SP-16 APP is read from a local checkout named by `SP16_APP_CHECKOUT`. Without that variable it is skipped.

```sh
SP16_APP_CHECKOUT=/path/to/sp16-app tools/universal-drift.py --app sp16-app
```

For each app with changes:

1. Read the listed commits, then the diff of the watched paths (`--diff`). Look for new or renumbered tags in
   `src/model/fields.def` and the model headers, changed laws (`EnvTime`, `LfoLaw`, `Scales`), new or reordered effects
   (`EffectRegistryOrder`, `fx/knobs/`), and a changed bundle or folder layout (`services/store`, the README).
2. Update the app's rules file: its header comment first, then the code. Something this app cannot hold becomes a
   `Lost` note. Something it can only hold approximately becomes an `Approx` note.
3. Add a test to `tests/unit/universal/` that writes the new shape by hand and checks the conversion. Make sure it
   fails without the change.
4. Run the short checks.

   ```sh
   tools/quick-tests.py src/services/universal
   ```

5. Move the pin, and commit the rules, the test and the table together.

   ```sh
   tools/universal-drift.py --bump freesp16
   ```

A change that touches only paths the rules do not depend on still gets a pin bump, so the next check starts from it.

## Adding an app

1. Add its folders to `sourceFolders()` in `Sources.cpp`, a value to `App` in `Universal.h` (with its name and badge),
   and its cases to the dispatch in `Sources.cpp`.
2. Write `sources/<App>.cpp` with its trace (the shapes that identify it), its raw conversion and its scene laws.
3. Add a row to `upstreams.tsv` and tests to `tests/unit/universal/`.

## Rules for this folder

- Only public sources, or what an app's author allows, go in. Nothing from firmware, disassembly or a private group.
- SP-16 APP's code is private. Its checkout path comes from `SP16_APP_CHECKOUT` and never goes into this repository.
  Only its own-design features are read, credited to tristantinus.
- The stock importer's table (`services/interop/sp16`) is not changed from here.
- Never write the other app's files. OPEN always imports a copy.
