"""Verify the device constructor's type boundary using an already compiled P4 profile.

Run after the device-offline release build:
    python check_identity.py PATH_TO_PINNED_RUSTC PATH_TO_CARGO_TARGET_DIR
"""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rustc", type=Path)
    parser.add_argument("target_dir", type=Path)
    args = parser.parse_args()
    triple = "riscv32imafc-esp-espidf"
    target = args.target_dir.resolve()
    build = target / triple / "release" / "build"
    fixture = Path(__file__).with_name("device_identity.rs").resolve()
    flags = [
        "--crate-type=lib", "--edition=2024", f"--target={triple}",
        "--emit=metadata", "--error-format=json", str(fixture),
    ]
    for crate, feature in [("core", None), ("compiler_builtins", None),
                           ("arti_client", "lab-device-state"), ("tor_rtcompat", "lab-offline")]:
        candidates = []
        for meta in build.glob(f"*/*/out/lib{crate}-*.rmeta"):
            if feature is not None:
                marker = meta.parent.parent / "fingerprint" / f"lib-{crate}.json"
                if feature not in json.loads(json.loads(marker.read_text())["features"]):
                    continue
            candidates.append(meta)
        if not candidates:
            parser.error(f"no compiled P4 metadata for {crate} with feature {feature!r}")
        meta = max(candidates, key=lambda path: path.stat().st_mtime_ns)
        flags.extend(["--extern", f"{crate}={meta}"])
    for directory in [build, target / "release" / "build"]:
        flags.extend(f"-Ldependency={out}" for out in directory.glob("*/*/out"))

    with tempfile.TemporaryDirectory() as temp_dir:
        temp = Path(temp_dir)
        flags.extend(["-o", str(temp / "probe.rmeta")])
        response = temp / "identity.rsp"
        response.write_text("\n".join(flags) + "\n", encoding="utf-8")
        result = subprocess.run([str(args.rustc), f"@{response}"], capture_output=True, text=True)
    errors = []
    for line in result.stderr.splitlines():
        diagnostic = json.loads(line)
        if diagnostic["level"] == "error" and not diagnostic["message"].startswith("aborting due to "):
            errors.append(diagnostic)
            print(diagnostic["rendered"], end="")
    if result.returncode != 1 or len(errors) != 1 or (errors[0]["code"] or {}).get("code") != "E0061":
        raise SystemExit("FAIL: expected only E0061")
    if not any(Path(s["file_name"]) == fixture and
               any("TorClient::create_device_offline(runtime, &hosted)" in line["text"] for line in s["text"])
               for s in errors[0]["spans"]):
        raise SystemExit("FAIL: expected refusal of hosted Unix identity policy at the device constructor")
    print("PASS: P4 rustc rejected the Unix identity configuration with E0061.")


if __name__ == "__main__":
    main()
