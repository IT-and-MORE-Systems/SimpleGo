"""Apply the SG-TOR-004D experiment to a fresh copy of the #021 laboratory."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tomllib

HERE = Path(__file__).resolve().parent
BASE = HERE.parent / "arti-p4"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--source", help="upstream Arti URL or local upstream mirror")
    args = parser.parse_args()
    lab = args.destination.resolve()
    cmd = [sys.executable, str(BASE / "prepare.py"), str(lab)]
    if args.source:
        cmd.extend(["--source", args.source])
    subprocess.run(cmd, check=True)

    # Reuse the baseline's checksum-verified archive loader.
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(BASE))
    from prepare import unpack

    packages = tomllib.loads((lab / "Cargo.lock").read_text(encoding="utf-8"))["package"]
    sqlite, = (p for p in packages if p["name"] == "libsqlite3-sys" and p["version"] == "0.39.1")
    unpack(sqlite, lab / "p4-deps")
    shutil.copyfile(HERE / "memory_vfs.c", lab / "p4-deps/libsqlite3-sys-0.39.1/sqlite3/memory_vfs.c")
    test_dir = lab / "p4-runtime-probe/tests"
    test_dir.mkdir()
    shutil.copyfile(HERE / "private_constructor.rs", test_dir / "private_constructor.rs")
    subprocess.run(["git", "apply", "--whitespace=error", HERE / "storage.patch"], cwd=lab, check=True)


if __name__ == "__main__":
    main()
