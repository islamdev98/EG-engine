#!/usr/bin/env python3
"""Refresh third_party/ar_lang from an Ar.Language checkout.

    python scripts/sync_ar_lang.py ../Ar.Language

Copies src/ar_lang/*.py, replaces the old copy and records the source commit in
third_party/ar_lang/VENDORED.md. Nothing else in the checkout is read.
"""

import pathlib
import re
import shutil
import subprocess
import sys


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    source = pathlib.Path(sys.argv[1]).resolve() / "src" / "ar_lang"
    if not (source / "__init__.py").is_file():
        print(f"error: {source} is not an ar_lang package", file=sys.stderr)
        return 1
    root = pathlib.Path(__file__).resolve().parent.parent
    target = root / "third_party" / "ar_lang"
    notes = target / "VENDORED.md"
    old_notes = notes.read_text(encoding="utf-8") if notes.is_file() else None

    commit = subprocess.run(
        ["git", "-C", str(source), "rev-parse", "HEAD"],
        capture_output=True, text=True, check=False,
    ).stdout.strip() or "unknown"

    for path in target.glob("*.py"):
        path.unlink()
    target.mkdir(parents=True, exist_ok=True)
    for path in sorted(source.glob("*.py")):
        shutil.copy2(path, target / path.name)

    if old_notes is not None:
        notes.write_text(
            re.sub(r"Source commit: `[^`]*`", f"Source commit: `{commit}`", old_notes),
            encoding="utf-8",
        )
    print(f"ar_lang synced from commit {commit}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
