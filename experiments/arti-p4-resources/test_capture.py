"""Synthetic parser regressions only. No target measurements are represented here."""
import io
import json
import unittest

from capture import Capture


def fixture():
    records = [dict(event="boot", profile="C", elf_sha256="fixture", psram_bytes=8000000,
                    cpu_hz=400000000, cores=2, revision=301, tick_hz=100)]
    def event(name, value):
        records.append(dict(event=name, value=value))
    seq = 0
    def phase(number, cycle):
        nonlocal seq
        seq += 1
        records.append(dict(event="phase", phase=number, cycle=cycle, seq=seq, us=seq,
                            core=int(number in (20, 21)), tasks=4, internal_stack=1, stack_free_bytes=40,
                            internal=[100, 20, 40, 0], psram=[100, 20, 40, 0], other_fail=0))
    phase(1, 0)
    event("aligned_zeroed_realloc_placement", 1)
    phase(20, 0)
    event("timer_us", 50000)
    phase(2, 0)
    event("sqlite_external_arena", 1536 * 1024)
    for n in range(11):
        phase(3, n)
        if n == 0:
            event("provider_denials", 2)
            phase(21, 0)
            event("atomic_final_before_cas", (1 << 32) + 512)
            event("sqlite_mutex_busy", 5)
        event("sqlite_used", 500)
        event("sqlite_highwater", 600)
        phase(4, n)
        phase(5, n)
    event("sqlite_nomem", 0)
    phase(6, 10)
    records.append(dict(event="result", status="PASS", rc=0, alloc_fail=0))
    return records


class TestCapture(unittest.TestCase):
    def verify_records(self, records, prefix=b"ESP-ROM:fixture\n", suffix=b""):
        capture = Capture("fixture", io.StringIO())
        data = prefix + b"".join(b"SG27 " + json.dumps(r).encode() + b"\n" for r in records) + suffix
        for start in range(0, len(data), 59):
            capture.feed(data[start:start+59])
        capture.verify()

    def test_fragmented_complete(self):
        self.verify_records(fixture())

    def test_incomplete_or_reset(self):
        for records, prefix, suffix in [(fixture()[:-1], b"ESP-ROM:test\n", b""),
                                        (fixture(), b"", b""), (fixture(), b"ESP-ROM:test\n", b"ESP-ROM:test\n")]:
            with self.assertRaises(ValueError):
                self.verify_records(records, prefix, suffix)

    def test_wrong_image_missing_work_or_retained_heap(self):
        r = fixture()
        r[0]["elf_sha256"] = "other"
        with self.assertRaises(ValueError):
            self.verify_records(r)
        with self.assertRaises(ValueError):
            self.verify_records([v for v in fixture() if v.get("phase") != 21])
        r = fixture()
        next(v for v in r if v.get("phase") == 5 and v["cycle"] == 10)["internal"][0] -= 1
        with self.assertRaises(ValueError):
            self.verify_records(r)


if __name__ == "__main__":
    unittest.main()
