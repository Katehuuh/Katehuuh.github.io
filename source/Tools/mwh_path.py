"""A machine path for the Python tools, as Tools/mwh_path.ps1 gives it to the PowerShell ones (the names are listed there): the
environment variable of that name, else the same key in Tools/local_paths.json (beside this file, not in git), else an error naming
what to set.

    sys.path.insert(0, <the Tools folder>)      (python -I does not put a script's own folder on the path)
    from mwh_path import mwh_path
    engine = mwh_path("MWH_ENGINE")
"""
import json
import os
from pathlib import Path

LOCAL = Path(__file__).resolve().parent / "local_paths.json"


def mwh_path(name: str, optional: bool = False) -> str:
    """The path set for `name`; "" when it is not set and `optional`, else SystemExit."""
    value = os.environ.get(name)
    if not value and LOCAL.exists():
        value = json.loads(LOCAL.read_text(encoding="utf-8-sig")).get(name)
    if not value and not optional:
        raise SystemExit(f"set {name} (an environment variable, or a key in Tools/local_paths.json): see Tools/mwh_path.ps1")
    return value or ""


def beside(name: str, folder: str) -> str:
    """A folder next to the one `name` sets (the Creator's capture sessions: editor_rig, editor_sim, editor_look beside
    MWH_PARITY_CAPTURES's editor)."""
    return os.path.join(os.path.dirname(os.path.normpath(mwh_path(name))), folder)
