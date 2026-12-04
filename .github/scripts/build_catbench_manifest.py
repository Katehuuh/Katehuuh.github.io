#!/usr/bin/env python3
"""Scan CatBench/assets/ and emit CatBench/manifest.json.

Models are sorted by the date their files were first committed: most recent
on the left of the grid, earliest on the right. So a fresh upload jumps to
the leftmost column.


Single drop folder. File kind is determined by extension plus an optional
`-svg` or `-python` suffix on raster filenames:

  <model>.svg                  -> SVG source (never modified by the pipeline)
  <model>-svg.{png|jpg|gif}    -> SVG cell display raster (CI renders from
                                  .svg via render_svg_preview.mjs, or model-only image)
  <model>.py                   -> Python source (auto-rendered if no raster)
  <model>-python.{png|jpg|gif} -> Python output, raster
  <model>.{png|jpg|gif}        -> bare raster, treated as Python output

Filename stem is lowercased, spaces/underscores collapse to dashes.
`GpT-5.5.svg`, `gpt 5.5.py`, `GPT_5.5-python.jpg` all join as model `gpt-5.5`.
"""
from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
CATBENCH = ROOT / "demos" / "CatBench"
ASSETS_DIR = CATBENCH / "assets"
# Sits next to this file, so moving the scripts folder cannot break it again.
RENDER_SCRIPT = Path(__file__).resolve().parent / "render_python.py"

RASTER_EXTS = {".png", ".jpg", ".jpeg", ".gif"}
SITE = "https://katehuuh.github.io/demos/CatBench/"
SVG_RASTER_SUFFIX = "-svg"
PY_RASTER_SUFFIX = "-python"


def normalize(stem: str) -> str:
    return re.sub(r"[_\s]+", "-", stem.strip().lower())


def display_name(stem: str) -> str:
    return re.sub(r"[_\s]+", " ", stem.strip())


def utc(iso: str) -> str:
    """Same instant, always spelled in UTC. Git prints whatever offset the
    author had, and the grid sorts these as plain strings, so a +02:00 stamp
    would land in the wrong column."""
    try:
        dt = datetime.fromisoformat(iso)
    except ValueError:
        return iso
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return dt.astimezone(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z")


def file_first_commit(path: Path) -> str:
    """ISO date of the earliest commit touching this file. Falls back to now
    for uncommitted files so they sort to the leftmost column."""
    rel = path.relative_to(ROOT).as_posix()
    try:
        result = subprocess.run(
            # --follow crosses renames, so retitling a model keeps the date it
            # was actually benched instead of jumping to the front of the grid.
            # It does not compose with --reverse (together they return only the
            # rename commit), so read the list oldest-last instead.
            ["git", "log", "--follow", "--format=%aI", "--", rel],
            capture_output=True, text=True, cwd=ROOT, check=False,
        )
        lines = [l.strip() for l in (result.stdout or "").splitlines() if l.strip()]
        if lines:
            return utc(lines[-1])
    except Exception:
        pass
    return utc(datetime.now(timezone.utc).isoformat(timespec="seconds"))


def looks_like_svg(path: Path) -> bool:
    try:
        with path.open("r", encoding="utf-8", errors="replace") as f:
            head = f.read(1024).lstrip("﻿").lstrip()
    except OSError:
        return False
    return head.startswith("<?xml") or head.startswith("<svg") or head.startswith("<!--")


def scan() -> dict:
    models: dict[str, dict] = {}
    if not ASSETS_DIR.is_dir():
        return models

    # display_name candidates per key: higher priority wins. .py is the
    # cleanest source of a model name, so it always beats raster suffixes
    # whose stems are lowercased on the user's side.
    PRI_PY = 4
    PRI_RASTER = 3   # bare or -python or -svg raster files
    PRI_SVG_FILE = 2
    name_pri: dict[str, int] = {}

    def propose(key: str, priority: int, stem: str) -> None:
        if key not in name_pri or priority > name_pri[key]:
            name_pri[key] = priority
            models[key]["display_name"] = display_name(stem)

    if not ASSETS_DIR.is_dir():
        return models

    for f in sorted(ASSETS_DIR.iterdir()):
        ext = f.suffix.lower()
        stem = f.stem

        if ext == ".svg":
            key = normalize(stem)
            models.setdefault(key, {"display_name": ""})
            if looks_like_svg(f):
                models[key]["svg_source"] = f"assets/{f.name}"
                models[key].setdefault("svg", f"assets/{f.name}")
                models[key].pop("svg_error", None)
            elif "svg" not in models[key]:
                models[key]["svg_error"] = "file is not valid SVG markup"
                print(f"  ! svg invalid: {f.name}", file=sys.stderr)
            propose(key, PRI_SVG_FILE, stem)

        elif ext == ".py":
            key = normalize(stem)
            models.setdefault(key, {"display_name": ""})
            models[key]["python_source"] = f"assets/{f.name}"
            propose(key, PRI_PY, stem)

        elif ext in RASTER_EXTS:
            stem_norm = normalize(stem)
            if stem_norm.endswith(SVG_RASTER_SUFFIX):
                base_norm = stem_norm[: -len(SVG_RASTER_SUFFIX)]
                models.setdefault(base_norm, {"display_name": ""})
                models[base_norm]["svg"] = f"assets/{f.name}"
                base_stem = re.sub(r"-svg$", "", stem, flags=re.IGNORECASE)
                propose(base_norm, PRI_RASTER, base_stem)
            elif stem_norm.endswith(PY_RASTER_SUFFIX):
                base_norm = stem_norm[: -len(PY_RASTER_SUFFIX)]
                models.setdefault(base_norm, {"display_name": ""})
                if "python_render" not in models[base_norm]:
                    models[base_norm]["python_render"] = f"assets/{f.name}"
                base_stem = re.sub(r"-python$", "", stem, flags=re.IGNORECASE)
                propose(base_norm, PRI_RASTER, base_stem)
            else:
                key = normalize(stem)
                models.setdefault(key, {"display_name": ""})
                if "python_render" not in models[key]:
                    models[key]["python_render"] = f"assets/{f.name}"
                propose(key, PRI_RASTER, stem)

    return models


def render_missing(models: dict) -> None:
    for key, m in models.items():
        if "python_source" not in m or "python_render" in m:
            continue
        src = CATBENCH / m["python_source"]
        # Auto-render output: <stem>-python.jpg in the same folder
        out = src.with_name(f"{src.stem}-python.jpg")
        cmd = [sys.executable, str(RENDER_SCRIPT), str(src), str(out)]
        # Kitten scripts routinely end with plt.savefig('kitten.png'). Run from
        # a scratch directory so that relative write lands there and not in the
        # repo root, same as the submission pipeline does.
        with tempfile.TemporaryDirectory() as scratch:
            result = subprocess.run(cmd, capture_output=True, text=True, cwd=scratch)
        if result.returncode == 0 and out.exists():
            m["python_render"] = f"assets/{out.name}"
        else:
            err = (result.stderr or result.stdout or "").strip()
            m["python_error"] = err.splitlines()[-1] if err else f"render exit {result.returncode}"
            print(f"  ! render failed for {key}: {m['python_error']}", file=sys.stderr)


def annotate_first_seen(models: dict) -> None:
    """Take the earliest first-commit date across each model's files."""
    for key, m in models.items():
        candidates: list[str] = []
        for field in ("svg", "python_source", "python_render"):
            if field in m:
                p = CATBENCH / m[field]
                if p.exists():
                    candidates.append(file_first_commit(p))
        m["added"] = min(candidates) if candidates else utc(
            datetime.now(timezone.utc).isoformat(timespec="seconds"))


# Release dates where first-commit order is wrong (a model added later than a
# newer one). Everything else sorts by first commit.
RELEASED = {
    "claude-haiku-4.5": "2025-10-15T00:00:00Z",
    "deepseek-v4.1-flash-1017": "2026-10-17T00:00:00Z",
    "glm-5.3": "2026-08-23T08:00:00Z",
    "gpt-5.6-luna": "2026-07-09T23:44:00Z",
    "gpt-5.6-terra": "2026-07-09T23:44:00Z",
    "inkling-2-small": "2026-10-01T00:00:00Z",
    "minimax-m3.1-flash": "2026-09-01T00:00:00Z",
    "muse-ember-1.0": "2026-10-15T00:00:00Z",
    "muse-wonder-1.0": "2026-10-15T00:00:00Z",
    "qwen3.8-max": "2026-08-23T05:00:00Z",
}

# Models judged not to have moved the benchmark forward; the page hides them
# behind "show all". Models not listed here (new submissions) show by default.
MINOR = {
    "claude-fable-5",
    "claude-fable-5.1",
    "claude-haiku-5.5",
    "claude-opus-4.7",
    "claude-opus-4.8",
    "claude-sonnet-5",
    "claude-sonnet-5-high",
    "deepseek-v4-flash-thinking",
    "deepseek-v4-pro-thinking",
    "deepseek-v4.1-flash-1017",
    "gemini-3.5-flash",
    "gemini-3.7-flash",
    "gemini-4-argon",
    "gemini-4-carbon",
    "gemini-4-hydrogen",
    "glm-5.2",
    "glm-5.3",
    "glm-5.3-flash",
    "gpt-5.5",
    "gpt-5.6-luna",
    "gpt-5.6-sol",
    "gpt-6-astra",
    "gpt-6-luna",
    "gpt-6-sol",
    "gpt-6.1-sol",
    "gpt-6.1-terra",
    "gpt-6.2-sol",
    "grok-4.5",
    "grok-4.6-high",
    "grok-4.7",
    "grok-build-0.1",
    "inkling",
    "inkling-2-small",
    "kimi-k3",
    "kimi-k3.1-pro",
    "laguna-m.1-225b-a32b",
    "laguna-xs.2-33b-a3b",
    "mimo-v2.5-pro",
    "minimax-m3",
    "minimax-m3.1-flash",
    "mistral-large-4",
    "muse-ember-1.0",
    "muse-spark-1.1",
    "muse-spark-1.3",
    "muse-wonder-1.0",
    "nemotron-3-ultra",
    "north-mini-code-1.0-30b",
    "opus-5.5",
    "qwen3.7-max",
    "qwen3.8-27b-exl3-5.00bpw",
    "qwen3.8-max",
    "qwopus3.6-27b-fusion-exl3-4.5bpw",
    "solar-pro4",
}


def main() -> int:
    models = scan()
    render_missing(models)
    annotate_first_seen(models)

    # Sort: newest first commit on the left, oldest on the right.
    for key, m in models.items():
        if key in RELEASED:
            m["released"] = RELEASED[key]
        if key in MINOR:
            m["minor"] = True
    ordered = sorted(models.items(),
                     key=lambda kv: kv[1].get("released", kv[1].get("added", "")), reverse=True)
    # base and updated make this file usable from outside the page: paths in
    # it are relative, and `updated` is the newest entry's date, so a poller
    # can tell "something landed" without diffing the whole thing.
    manifest = {
        "base": SITE,
        "updated": max((m.get("added", "") for m in models.values()), default=None),
        "models": dict(ordered),
        "prompts": {
            "svg": "Create a detailed SVG image of a cute kitten.",
            "python": "Write a Python script that draws a cute kitten using matplotlib.",
        },
    }

    out_path = CATBENCH / "manifest.json"
    out_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"manifest: {len(models)} models -> {out_path.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
