#!/usr/bin/env python3
"""
GnuChanVideoEditor build script (makefile.py)

Commands:
  python3 makefile.py            # build all targets
  python3 makefile.py build      # build all targets
  python3 makefile.py clean      # remove build artifacts
  python3 makefile.py install    # install binaries (placeholder)

Notes:
  - UI: C + X11
  - Backend: separate process (media/render engine)
  - Future deps: FFmpeg (libav*), OpenGL/GLX, PipeWire, VA-API
"""

import argparse
import os
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
BUILD_DIR = ROOT / "build"
SRC = ROOT / "src"

CC = os.environ.get("CC", "cc")
CFLAGS = os.environ.get("CFLAGS", "-std=c11 -Wall -Wextra -Wpedantic -g -Isrc").split()
LDFLAGS_UI = os.environ.get("LDFLAGS_UI", "-lX11 -lavformat -lavcodec -lavutil -lswscale -lswresample -lpulse-simple -lpulse -lpthread -lm").split()
LDFLAGS_BACKEND = os.environ.get("LDFLAGS_BACKEND", "").split()

TARGETS = {
    "GnuChanVideoEditor": {
        "sources": [
            SRC / "ui" / "main.c",
            SRC / "ui" / "ui_app.c",
            SRC / "ui" / "ui_window.c",
            SRC / "ui" / "ui_layout.c",
            SRC / "ui" / "ui_theme.c",
            SRC / "ui" / "ui_timeline.c",
            SRC / "ui" / "ui_project.c",
            SRC / "ui" / "ui_preview.c",
            SRC / "ui" / "ui_export.c",
            SRC / "ipc" / "transport.c",
            SRC / "common" / "log.c",
        ],
        "ldflags": LDFLAGS_UI,
    },
    "GnuChanVideoEditor-backend": {
        "sources": [
            SRC / "backend" / "main.c",
            SRC / "backend" / "engine.c",
            SRC / "backend" / "media.c",
            SRC / "backend" / "renderer.c",
            SRC / "ipc" / "transport.c",
            SRC / "common" / "log.c",
        ],
        "ldflags": LDFLAGS_BACKEND,
    },
}


def run(cmd):
    print("+", " ".join(shlex.quote(str(c)) for c in cmd))
    subprocess.check_call(cmd)


def build():
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    for name, spec in TARGETS.items():
        out = BUILD_DIR / name
        sources = [str(p) for p in spec["sources"] if p.exists()]
        missing = [str(p) for p in spec["sources"] if not p.exists()]
        if missing:
            print(f"[warn] {name}: missing sources, skipping: {', '.join(missing)}")
            continue
        cmd = [CC, *CFLAGS, *sources, "-o", str(out), *spec["ldflags"]]
        run(cmd)
    print("Build finished.")


def clean():
    if BUILD_DIR.exists():
        for p in sorted(BUILD_DIR.rglob("*"), reverse=True):
            if p.is_file() or p.is_symlink():
                p.unlink()
            elif p.is_dir():
                p.rmdir()
        BUILD_DIR.rmdir()
    print("Clean finished.")


def install(prefix="/usr/local"):
    # Placeholder install step; extend when targets/layout stabilize.
    bin_dir = Path(prefix) / "bin"
    print(f"[info] install placeholder: would install binaries from {BUILD_DIR} to {bin_dir}")
    print("Install step not yet implemented.")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("command", nargs="?", default="build", choices=["build", "clean", "install"])
    parser.add_argument("--prefix", default="/usr/local")
    args = parser.parse_args()

    if args.command == "build":
        build()
    elif args.command == "clean":
        clean()
    elif args.command == "install":
        install(args.prefix)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as e:
        print(f"Command failed with exit code {e.returncode}", file=sys.stderr)
        sys.exit(e.returncode)
