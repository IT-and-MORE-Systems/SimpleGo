"""Verify profile manifests and extract the comparable static measurements from ELF/map reports."""
import hashlib
import json
from pathlib import Path
import re
import sys


def load_map_report(path):
    # IDF 6.1.1 size emits a warning for sram_seg before the JSON report.
    lines = path.read_text(encoding="utf-8").splitlines()
    return json.loads("\n".join(lines[lines.index("{"):]))


def measurement(path):
    manifest = json.loads((path / "sha256.json").read_text())
    for name, digest in manifest.items():
        if hashlib.sha256((path / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"{path.name}/{name}: SHA-256 mismatch")
    if manifest["arti_runtime_probe.elf"] not in (path / "image-info.txt").read_text():
        raise ValueError("ELF and binary app description differ")
    sections = {k: int(v) for k, v in re.findall(r"^(\.[\w.]+)\s+(\d+)\s+\d+",
                (path / "sections.txt").read_text(), re.M)}
    data = {"image": (path / "arti_runtime_probe.bin").stat().st_size,
            **{s: sections[s] for s in (".flash.text", ".flash.rodata", ".flash.appdesc", ".flash.init_array",
                                          ".flash.tdata", ".iram0.text", ".dram0.data", ".dram0.bss")}}
    data["diram"] = sum(data[s] for s in (".iram0.text", ".dram0.data", ".dram0.bss"))
    addresses = {s: int(v, 16) for v, s in re.findall(
        r"(0x[0-9a-f]+)\s+_(instruction_reserved_start|instruction_reserved_end|rodata_reserved_start|rodata_reserved_end) =",
        (path / "arti_runtime_probe.map").read_text())}
    page = int(re.search(r"^CONFIG_MMU_PAGE_SIZE=(\S+)", (path / "sdkconfig").read_text(), re.M)[1], 0)
    for kind in ("instruction", "rodata"):
        start, end = [addresses[f"{kind}_reserved_{name}"] for name in ("start", "end")]
        data[f"{kind}_span"] = end - start
        data[f"{kind}_mapped"] = ((end + page - 1) // page - start // page) * page
    def top(name):
        report = load_map_report(path / name)
        contributions = {obj: item["memory_types"].get("External RAM", {}).get("size", 0)
                         for obj, item in report.items()}
        return dict(sorted(contributions.items(), key=lambda entry: -entry[1])[:8])
    return {"bytes": data, "top_xip_objects": top("objects.json.log"),
            "top_xip_archives": top("archives.json.log"), "sha256": manifest}


def main():
    directory = Path(sys.argv[1])
    profiles = {key: measurement(directory / key) for key in "ABC"}
    if len({profile["sha256"]["sdkconfig"] for profile in profiles.values()}) != 1:
        raise ValueError("unmatched IDF configurations")
    print(json.dumps(profiles, indent=2))


if __name__ == "__main__":
    main()
