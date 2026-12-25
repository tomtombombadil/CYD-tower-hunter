"""Assemble the web-flasher site for GitHub Pages.

Runs in CI after the firmware builds. Copies each board's merged firmware into
the site and writes one ESP Web Tools manifest per board, plus boards.json for
the page. The board list is firmware/cyd-boards.json.
(Adapted from CYD-GoldBoxGameEngine, same author.)

    python tools/make_site.py --bins <dir of .bin files> --version <v> --out <site dir>
"""
import argparse
import datetime
import json
import pathlib
import shutil

ROOT = pathlib.Path(__file__).resolve().parent.parent


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bins", required=True, type=pathlib.Path)
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True, type=pathlib.Path)
    a = ap.parse_args()
    if a.out.exists():
        shutil.rmtree(a.out)
    shutil.copytree(ROOT / "web", a.out)
    shutil.copytree(ROOT / "docs" / "img", a.out / "img")
    (a.out / "firmware").mkdir()
    (a.out / "manifests").mkdir()
    boards = json.loads((ROOT / "firmware" / "cyd-boards.json").read_text(encoding="utf-8"))
    for b in boards:
        b["file"] = b["name"] + ".bin"
        src = a.bins / b["file"]        # a missing board stops the deploy
        shutil.copy2(src, a.out / "firmware" / b["file"])
        # The page flashes around the settings (0x9000-0xffff in
        # partitions-cyd.csv), so an update keeps them; the single file, for
        # flashing by hand, covers them with blanks.
        image = src.read_bytes()
        assert set(image[0x9000:0x10000]) == {0xFF}, "something is in the settings area"
        parts = []
        for offset, data in ((0, image[:0x9000]), (0x10000, image[0x10000:])):
            part = f"{b['name']}_{offset:x}.bin"
            (a.out / "firmware" / part).write_bytes(data)
            parts.append({"path": f"../firmware/{part}?v={a.version}", "offset": offset})
        b["size"] = src.stat().st_size
        (a.out / "manifests" / f"{b['name']}.json").write_text(json.dumps({
            "name": f"CYD Tower Hunter - {b['title']}",
            "version": a.version,
            "new_install_prompt_erase": True,
            # ?v=: a browser must not reuse the last version's cached copy.
            "builds": [{"chipFamily": b.get("chip", "ESP32"), "parts": parts}],
        }, indent=2), encoding="utf-8")
        print("added", b["file"])
    (a.out / "boards.json").write_text(json.dumps({
        "version": a.version,
        "built": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC"),
        "boards": boards,
    }, indent=2), encoding="utf-8")
    (a.out / ".nojekyll").write_text("", encoding="utf-8")


if __name__ == "__main__":
    main()
