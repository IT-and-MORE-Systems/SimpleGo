"""Capture an authorized, manually reset #027 C image, or verify its saved boot log."""
import argparse
import hashlib
import json
from pathlib import Path
import time


class Capture:
    def __init__(self, elf_sha, output):
        self.elf_sha = elf_sha
        self.output = output
        self.records = []
        self.pending = b""
        self.boot_banner = False
        self.finished = False

    def feed(self, chunk):
        self.pending += chunk
        while b"\n" in self.pending:
            line, self.pending = self.pending.split(b"\n", 1)
            if b"ESP-ROM:" in line:
                if self.boot_banner or self.records:
                    raise ValueError("reset during capture")
                self.boot_banner = True
            if any(marker in line for marker in (b"Guru Meditation", b"panic'ed", b"panicked at", b"abort() was called", b"Stack canary watchpoint")):
                raise ValueError("target panic")
            if b"SG27 {" not in line:
                continue
            record = json.loads(line.split(b"SG27 ", 1)[1])
            self.output.write(json.dumps(record) + "\n")
            self.output.flush()
            if self.finished:
                raise ValueError("record after completion")
            self.records.append(record)
            self.finished = record["event"] == "result"
        if len(self.pending) > 65536:
            raise ValueError("unterminated serial line")

    def verify(self):
        def require(condition, reason):
            if not condition:
                raise ValueError(reason)
        r = self.records
        require(self.boot_banner and self.finished and not self.pending.strip(), "incomplete boot-to-completion log")
        boot = r[0]
        require([v["event"] for v in r].count("boot") == 1 and boot["event"] == "boot"
                and boot["profile"] == "C" and boot["elf_sha256"] == self.elf_sha, "wrong or missing image identity")
        require(boot["psram_bytes"] > 0 and boot["cores"] == 2 and boot["cpu_hz"] == 400000000
                and boot["revision"] >= 301 and boot["tick_hz"] == 100, "board configuration")
        require(r[-1].get("status") == "PASS" and r[-1]["alloc_fail"] == r[-1]["rc"] == 0, "target failed")
        phases = [v for v in r if v["event"] == "phase"]
        expected = [(1, 0), (20, 0), (2, 0)]
        for n in range(11):
            expected.append((3, n))
            if n == 0:
                expected.append((21, 0))
            expected.extend([(4, n), (5, n)])
        expected.append((6, 10))
        require([(v["phase"], v["cycle"]) for v in phases] == expected, "missing or reordered workload phase")
        for seq, row in enumerate(phases, 1):
            require(row["seq"] == seq and row["core"] == int(row["phase"] in (20, 21)), "sequence or core")
            require(row["internal_stack"] == 1 and row["stack_free_bytes"] > 0
                    and row["other_fail"] == 0 and row["tasks"] > 0, "stack, tasks or allocator")
            for region in ("internal", "psram"):
                free, low, largest, fail = row[region]
                require(0 <= low <= free and 0 < largest <= free and fail == 0, "heap evidence")
        require(all(a["us"] <= b["us"] for a, b in zip(phases, phases[1:])), "non-monotonic phases")
        def values(name):
            return [v["value"] for v in r if v["event"] == name]
        require(values("sqlite_mutex_busy") == [5] and values("atomic_final_before_cas") == [(1 << 32) + 512]
                and values("provider_denials") == [2] and values("aligned_zeroed_realloc_placement") == [1]
                and values("sqlite_nomem") == [0] and values("sqlite_external_arena") == [1536 * 1024], "missing positive controls")
        waits = values("timer_us")
        require(len(waits) == 1 and 40000 <= waits[0] <= 2000000, "timer progress")
        used, high = values("sqlite_used"), values("sqlite_highwater")
        require(len(used) == len(high) == 11 and all(0 < u <= h <= 1536 * 1024 for u, h in zip(used, high)),
                "SQLite high-water")
        ends = [v for v in phases if v["phase"] == 5 and v["cycle"] > 0]
        require(all((v["tasks"], v["internal"][0], v["psram"][0]) ==
                    (ends[0]["tasks"], ends[0]["internal"][0], ends[0]["psram"][0]) for v in ends),
                "post-warm-up retention or task variation requires investigation")
        require(phases[-1]["tasks"] == phases[0]["tasks"], "runtime tasks remain after shutdown")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--port")
    source.add_argument("--replay", type=Path)
    parser.add_argument("--elf", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="new private directory")
    args = parser.parse_args()
    digest = hashlib.sha256(args.elf.read_bytes()).hexdigest()
    args.out.mkdir(parents=True, exist_ok=False)
    try:
        with (args.out / "records.jsonl").open("x", encoding="utf-8") as records:
            capture = Capture(digest, records)
            if args.replay:
                capture.feed(args.replay.read_bytes())
            else:
                import serial
                with (args.out / "serial.raw").open("xb", buffering=0) as raw:
                    dev = serial.Serial(port=None, baudrate=115200, timeout=0.25)
                    dev.dtr = dev.rts = False
                    dev.port = args.port
                    with dev:
                        print("Capture armed. Reset the identified board once.", flush=True)
                        deadline = time.monotonic() + 120
                        quiet_until = None
                        while time.monotonic() < deadline:
                            chunk = dev.read(min(dev.in_waiting or 1, 16384))
                            raw.write(chunk)
                            capture.feed(chunk)
                            if capture.finished and quiet_until is None:
                                quiet_until = time.monotonic() + 2
                            if quiet_until and time.monotonic() >= quiet_until:
                                break
            capture.verify()
    except Exception as exc:
        status = {"status": "FAIL", "reason": str(exc)}
    else:
        status = {"status": "PASS"}
    (args.out / "status.json").write_text(json.dumps(status) + "\n", encoding="utf-8")
    print(status)
    return int(status["status"] != "PASS")


if __name__ == "__main__":
    raise SystemExit(main())
