"""Build one or more #027 profiles in a prepared lab with an activated IDF/Rust environment."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

TARGET = "riscv32imafc-esp-espidf"
PROFILES = {"A": "platform", "B": "scheduler", "C": "constructor"}


def run(args, lab, log):
    with log.open("w", encoding="utf-8") as out:
        result = subprocess.run(args, cwd=lab, stdout=out, stderr=subprocess.STDOUT)
    if result.returncode:
        raise SystemExit(f"{args[0]} failed ({result.returncode}): {log}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("lab", type=Path)
    parser.add_argument("profiles", choices=PROFILES, nargs="+")
    args = parser.parse_args()
    lab = args.lab.resolve()
    build = lab / "idf"
    idf = Path(os.environ["IDF_PATH"])
    os.environ.update(RUSTUP_TOOLCHAIN="nightly-2026-10-19", CARGO_NET_OFFLINE="true",
                      CARGO_TARGET_DIR=str(lab / "target"),
                      CARGO_TARGET_RISCV32IMAFC_ESP_ESPIDF_RUSTFLAGS="--cfg espidf_time64 --cfg espidf_picolibc",
                      CC_riscv32imafc_esp_espidf="riscv32-esp-elf-gcc", AR_riscv32imafc_esp_espidf="riscv32-esp-elf-ar",
                      LIBSQLITE3_FLAGS="-DSQLITE_OMIT_WAL -DSQLITE_MAX_MMAP_SIZE=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_ENABLE_MEMSYS5",
                      CFLAGS_riscv32imafc_esp_espidf=f"@{build.as_posix()}/toolchain/cflags -DESP_PLATFORM -D_GNU_SOURCE -I{build.as_posix()}/config -I{idf.as_posix()}/components/esp_libc/platform_include")
    driver = [sys.executable, idf / "tools/idf.py", "-C", lab / "p4-image", "-B", build]
    run([*driver, "-D", f"SDKCONFIG={lab.as_posix()}/sdkconfig", "-D", "IDF_TARGET=esp32p4",
         "-D", f"PROBE_ARCHIVE={lab.as_posix()}/profile.a", "reconfigure"], lab, lab / "configure-profiles.log")
    for profile in args.profiles:
        out = lab / "matched" / profile
        out.mkdir(parents=True, exist_ok=True)
        cargo = ["--locked", "-p", "p4-runtime-probe", "--no-default-features", "--features",
                 PROFILES[profile], "--target", TARGET]
        run(["cargo", "tree", *cargo, "-e", "normal,build,features", "-f", "{p} {f}"], lab, out / "features.txt")
        run(["cargo", "build", "--release", *cargo, "-Zbuild-std=std,panic_abort"], lab, out / "rust.log")
        shutil.copyfile(lab / "target" / TARGET / "release/libp4_runtime_probe.a", lab / "profile.a")
        run([*driver, "build"], lab, out / "link.log")
        for path in [lab / "sdkconfig", lab / "profile.a", build / "flasher_args.json",
                     build / "bootloader/bootloader.bin", build / "partition_table/partition-table.bin",
                     *(build / f"arti_runtime_probe.{ext}" for ext in ["bin", "elf", "map"])]:
            dest = out / (path.relative_to(build) if path.is_relative_to(build) else path.name)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, dest)
        elf = out / "arti_runtime_probe.elf"
        run(["riscv32-esp-elf-size", "-A", elf], lab, out / "sections.txt")
        run(["riscv32-esp-elf-nm", "-S", "--size-sort", "-C", elf], lab, out / "symbols.txt")
        run([sys.executable, "-m", "esp_idf_size", "--archives", "--format", "json2", out / "arti_runtime_probe.map"],
            lab, out / "archives.json.log")
        run([sys.executable, "-m", "esp_idf_size", "--files", "--format", "json2", out / "arti_runtime_probe.map"],
            lab, out / "objects.json.log")
        run([sys.executable, "-m", "esptool", "image-info", out / "arti_runtime_probe.bin"], lab, out / "image-info.txt")
        hashes = {p.relative_to(out).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(out.rglob("*"))
                  if p.is_file() and p.name != "sha256.json"}
        (out / "sha256.json").write_text(json.dumps(hashes, indent=2) + "\n")
        print(f"Built {profile}: {out}", flush=True)


if __name__ == "__main__":
    main()
