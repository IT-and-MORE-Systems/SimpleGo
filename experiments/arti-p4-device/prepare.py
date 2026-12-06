"""Materialize the isolated #025 constructor laboratory from its verified #023 base."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path, help="new directory, outside the SimpleGo worktree")
    parser.add_argument("--source", help="optional local mirror of the pinned upstream Arti checkout")
    args = parser.parse_args()
    lab = args.destination.resolve()
    cmd = [sys.executable, HERE.parent / "arti-p4-storage" / "prepare.py", lab]
    if args.source:
        cmd.extend(["--source", args.source])
    subprocess.run(cmd, check=True)
    subprocess.run(["git", "apply", "--whitespace=error", HERE / "device.patch"], cwd=lab, check=True)
    sources = HERE / "files"
    for src in sources.rglob("*"):
        if src.is_file():
            target = lab / src.relative_to(sources)
            target.parent.mkdir(parents=True, exist_ok=True)
            with src.open("rb") as source, target.open("xb") as dest:
                shutil.copyfileobj(source, dest)


if __name__ == "__main__":
    main()
