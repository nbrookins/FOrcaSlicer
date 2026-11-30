# Snapmaker Connect bundle patches

The Device tab and the print dialog are Snapmaker's Flutter web app (`resources/web/flutter_web`), staged
from the Snapmaker Connect release pinned in `.github/connect-bundle.lock.json`. FOrcaSlicer ships it with
a few patches to the compiled `main.dart.js`; these scripts reproduce them from Snapmaker's original.

| Script | What it does |
|---|---|
| `patch_main_dart.py main.dart.js [VERSION]` | Applies the patch table for the bundle's version (read from `version.json` next to the file, or given). Idempotent; every site must match exactly once. |
| `dark_assets.py FLUTTER_WEB_DIR` | Writes the `*_dark` SVG/PNG variants the dark-mode patches load (toolhead drawing, placeholder pictures). |
| `png_pixels.py FILE x,y ...` | Prints pixel colours; used to check screenshots and placeholder colours. |

Patches (per table):
- Print dialog: each filament is checked against its own head's nozzle diameter instead of head 1's, so
 mixed-nozzle-size jobs can be sent.
- Dark mode: the app follows the `dark_model=1` URL parameter the gateway already adds (Snapmaker hardcodes
 light); headers, selectors, buttons, progress bar, pause/play icons, toolhead cards and placeholder
 pictures get dark colours. Light mode keeps Snapmaker's original colours.

## Updating to a new Connect release

```sh
python3 scripts/packaging/stage_connect_bundle.py --platform macos-universal   # after bumping the lock file
cp resources/web/flutter_web/main.dart.js /tmp/main.dart.js.orig               # keep the original
python3 tools/connect_bundle/patch_main_dart.py resources/web/flutter_web/main.dart.js
python3 tools/connect_bundle/dark_assets.py resources/web/flutter_web
```

A new release has new minified names, so `patch_main_dart.py` stops with "no patch table". Add a table by
finding each site in the new file by what survives minification: asset paths, literal numbers and colour
values (each colour constant has the same RGB in every release). Check the result in the Device tab with
dark and light mode before committing the bundle.
