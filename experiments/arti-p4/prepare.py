"""Materialize the pinned P4 laboratory overlay in a new directory (Python 3.12+)."""
import argparse
import hashlib
import io
import os
import shutil
from pathlib import Path
import subprocess
import tarfile
import tomllib
import urllib.request

REVISION = "1feb307b60d84e6e87d5477728d2465b785e2f42"
UPSTREAM = "https://gitlab.torproject.org/tpo/core/arti.git"
OVERLAY = Path(__file__).resolve().parent


def run(*command, cwd=None):
    subprocess.run(command, cwd=cwd, check=True)


def unpack(package, destination):
    name, version = package["name"], package["version"]
    filename = f"{name}-{version}.crate"
    cargo_home = Path(os.environ.get("CARGO_HOME", Path.home() / ".cargo"))
    cached = next((cargo_home / "registry/cache").glob(f"*/{filename}"), None)
    if cached:
        data = cached.read_bytes()
    else:
        with urllib.request.urlopen(f"https://static.crates.io/crates/{name}/{filename}") as src:
            data = src.read()
    if hashlib.sha256(data).hexdigest() != package["checksum"]:
        raise ValueError(f"{filename} differs from upstream Cargo.lock")
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        archive.extractall(destination, filter="data")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path, help="new, preferably short, laboratory path")
    parser.add_argument("--source", default=UPSTREAM, help="upstream URL or local upstream mirror")
    args = parser.parse_args()
    destination = args.destination.resolve()
    destination.mkdir(parents=True, exist_ok=False)
    run("git", "clone", "--config", "core.autocrlf=false", "--no-checkout", "--", args.source, destination)
    run("git", "checkout", "--detach", REVISION, cwd=destination)
    lock = tomllib.loads((destination / "Cargo.lock").read_text(encoding="utf-8"))
    packages = {
        "async_executors": "0.7.0",
        "coarsetime": "0.1.38",
        "filetime": "0.2.29",
        "pwd-grp": "1.0.2",
        "radium": "0.7.0",
    }
    for name, version in packages.items():
        package, = (p for p in lock["package"] if (p["name"], p["version"]) == (name, version))
        unpack(package, destination / "p4-deps")
    shutil.copytree(OVERLAY / "probe", destination / "p4-runtime-probe")
    shutil.copytree(OVERLAY / "image", destination / "p4-image")
    run("git", "apply", "--whitespace=error", OVERLAY / "platform.patch", cwd=destination)


if __name__ == "__main__":
    main()
