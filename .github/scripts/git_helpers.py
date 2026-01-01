#!/usr/bin/env python3
"""Shared git utilities for the build pipeline."""
from __future__ import annotations

import subprocess
from pathlib import Path


def gallery_date_override(rel_path: str, cwd: Path) -> str | None:
    """The date a demo folder sets for itself in a `.gallery-date` file (one
    ISO-8601 line), for a demo whose commits carry a fixed date on purpose.
    `rel_path` is the folder or a file in it; flat demos have no folder."""
    path = cwd / rel_path
    folder = path if path.is_dir() else path.parent
    if folder.resolve() == (cwd / "demos").resolve():
        return None
    try:
        lines = (folder / ".gallery-date").read_text(encoding="utf-8").split()
    except OSError:
        return None
    return lines[0] if lines else None


def first_commit_iso(rel_path: str, cwd: Path) -> str | None:
    """ISO-8601 author date of the earliest commit that touched `rel_path`,
    or the folder's `.gallery-date` when it has one.
    Returns None if git fails or the path was never committed."""
    override = gallery_date_override(rel_path, cwd)
    if override:
        return override
    try:
        r = subprocess.run(
            ["git", "log", "--reverse", "--format=%aI", "--", rel_path],
            capture_output=True, text=True, cwd=cwd, check=False,
        )
        line = (r.stdout or "").strip().split("\n", 1)[0].strip()
        return line or None
    except Exception:
        return None
