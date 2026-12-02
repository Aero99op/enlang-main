"""Fault-tolerance, crash-recovery, and V5 tamper-detection suite for native C enlngdb.

Usage:
    python tests/test_enlngdb_fault_tolerance.py [enlngdb_exe]

Defaults to `website/enlngdb.exe` on Windows or `./enlngdb` on POSIX.
Runs all tests inside isolated temporary directories.
"""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_EXE = os.path.join(ROOT, "website", "enlngdb.exe") if os.name == "nt" else os.path.join(ROOT, "enlngdb")

passed = 0
failed = 0


def short_err(err):
    if "runtime error:" in err or "Sanitizer" in err:
        return err[:800]
    return err[-300:]


def check(name, cond, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print(f"PASS  {name}")
    else:
        failed += 1
        print(f"FAIL  {name}: {str(detail)[:1200]}")


def is_crash_exit(code):
    """Return True if process exit code indicates a native crash/signal (segfault, abort, stack overflow)."""
    if code is None:
        return True
    if os.name == "nt":
        # Windows NTSTATUS crash codes (e.g. 0xC0000005 access violation, 0xC00000FD stack overflow)
        return code < 0 or code >= 0xC0000000
    # POSIX negative signal or 128 + signal
    return code < 0 or code >= 128


def parse_cells(out):
    """Extract cell values from enlngdb ASCII result tables in order."""
    vals = []
    row_no = None
    for line in out.splitlines():
        if line.startswith("+"):
            row_no = 0 if row_no is None else row_no
            continue
        if line.startswith("|") and row_no is not None:
            if row_no > 0:
                vals.extend(c.strip() for c in line.strip().strip("|").split("|"))
            row_no += 1
            continue
        row_no = None
    return vals


def run_script(exe, workdir, script_name, script_text, timeout=120):
    script_path = os.path.join(workdir, script_name)
    with open(script_path, "w", encoding="utf-8") as f:
        f.write(script_text)
    proc = subprocess.run(
        [exe, script_name],
        cwd=workdir,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    return proc.returncode, proc.stdout, proc.stderr


def v5_layout(data):
    """Parse byte offsets of key regions in a single-table V5 .edb file."""
    assert data[:14] == b"ENLNG_C_EDB_V5", f"bad magic: {data[:16]!r}"
    # 16 magic + 64 db_name + 16 file_id + 4 table_cnt
    i = 16 + 64 + 16 + 4

    def u32():
        nonlocal i
        val = struct.unpack_from("<I", data, i)[0]
        i += 4
        return val

    def skip_text():
        nonlocal i
        n = u32()
        i += n

    # table name (64) + view_sql (len + bytes)
    i += 64
    skip_text()
    # col_count
    col_count = u32()
    for _ in range(col_count):
        i += 64 + 5
        for _ in range(4):
            skip_text()
        i += 8  # auto_next
    # index_count
    ix_count = u32()
    for _ in range(ix_count):
        skip_text()  # name
        i += 1       # is_unique
        ncols = u32()
        for _ in range(ncols):
            skip_text()

    table_meta_end = i
    rc, total = struct.unpack_from("<QQ", data, i)
    width = data[i + 16]
    i += 24
    rows_at = i
    offs_at = rows_at + total
    idx_at = offs_at + rc * width
    i = idx_at
    ns = u32()
    has_range = (ns & 0x80000000) != 0
    for _ in range(ns & 0x3FFFFFFF):
        _, n, nsp = struct.unpack_from("<III", data, i)
        i += 12 + n * 12 + nsp * 4
        if has_range:
            for mul in (12, 4, 4):
                c = u32()
                i += c * mul
    idx_end = i
    nb = u32()
    sums_at = i
    idx_crc_at = sums_at + nb * 4
    meta_crc_at = len(data) - 20
    end_mark_at = len(data) - 16
    return {
        "table_meta_end": table_meta_end,
        "rc": rc,
        "rows_at": rows_at,
        "offs_at": offs_at,
        "idx_at": idx_at,
        "idx_end": idx_end,
        "sums_at": sums_at,
        "idx_crc_at": idx_crc_at,
        "meta_crc_at": meta_crc_at,
        "end_mark_at": end_mark_at,
    }


def make_insert_batches(start_id, end_id, prefix, chunk_size=250, save_target=None):
    lines = []
    for base in range(start_id, end_id + 1, chunk_size):
        hi = min(end_id, base + chunk_size - 1)
        vals = ", ".join(f'({k}, "{prefix}-{k:05d}", {k * 10})' for k in range(base, hi + 1))
        lines.append("begin")
        lines.append(f"insert into t values {vals}")
        lines.append("commit")
        if save_target is not None:
            lines.append(f'save database to "{save_target}"')
    return "\n".join(lines) + "\n"


def test_mid_write_hard_kill(exe):
    """Commit 500 baseline rows, run heavy second batch (4000 inserts across saves),
    and abruptly proc.kill() across multiple kill timings."""
    tmp = tempfile.mkdtemp(prefix="enlngdb_kill_")
    try:
        baseline_script = (
            "type enlngdb\n"
            "use database killdb\n"
            "create table t with id integer primary key, name text, val integer\n"
            + make_insert_batches(1, 500, "base", chunk_size=250)
        )
        rc, out, err = run_script(exe, tmp, "init.enlngdb", baseline_script)
        check("mid-write kill setup: 500 baseline rows committed cleanly",
              rc == 0 and not is_crash_exit(rc), (rc, out[-300:], err[-300:]))

        edb_path = os.path.join(tmp, "killdb.edb")
        baseline_bytes = open(edb_path, "rb").read()

        verify_script = (
            "type enlngdb\n"
            "use database killdb\n"
            "find count(*), min(id), max(id), sum(val) from t\n"
            "find count(*), sum(val) from t where val >= 0\n"
        )
        rc, out, err = run_script(exe, tmp, "verify.enlngdb", verify_script)
        c = parse_cells(out)
        expected_500_sum = 500 * 501 // 2 * 10
        check("mid-write kill setup: baseline 500 rows verified",
              rc == 0 and c == ["500", "1", "500", str(expected_500_sum), "500", str(expected_500_sum)],
              (rc, c, out[-300:], err[-300:]))

        # Heavy second write batch: 4000 inserts across 16 explicit save checkpoints (triggers both WAL and full writes)
        heavy_script = (
            "type enlngdb\n"
            "use database killdb\n"
            + make_insert_batches(501, 4500, "batch", chunk_size=250, save_target="killdb.edb")
        )
        heavy_path = os.path.join(tmp, "heavy.enlngdb")
        with open(heavy_path, "w", encoding="utf-8") as f:
            f.write(heavy_script)

        # Measure full run duration on a scratch copy so kill timings hit early, mid, and late write windows
        measure_dir = os.path.join(tmp, "measure")
        os.makedirs(measure_dir, exist_ok=True)
        shutil.copyfile(edb_path, os.path.join(measure_dir, "killdb.edb"))
        t0 = time.perf_counter()
        rc_m, out_m, err_m = run_script(exe, measure_dir, "heavy.enlngdb", heavy_script)
        full_dur = max(0.05, time.perf_counter() - t0)
        check("mid-write kill calibration: 4000-row second batch completes cleanly",
              rc_m == 0 and not is_crash_exit(rc_m), (rc_m, out_m[-200:], short_err(err_m)))

        # Sweep 10 abrupt kills across multiple timings/fractions (including ultra-early and mid-save)
        timings = [0.005, 0.015, 0.03, full_dur * 0.15, full_dur * 0.30,
                   full_dur * 0.45, full_dur * 0.60, full_dur * 0.75, full_dur * 0.88, full_dur * 0.95]
        failures = []
        observed_counts = []
        for idx, delay in enumerate(timings):
            trial_dir = os.path.join(tmp, f"trial_{idx}")
            os.makedirs(trial_dir, exist_ok=True)
            shutil.copyfile(edb_path, os.path.join(trial_dir, "killdb.edb"))
            with open(os.path.join(trial_dir, "heavy.enlngdb"), "w", encoding="utf-8") as f:
                f.write(heavy_script)

            proc = subprocess.Popen(
                [exe, "heavy.enlngdb"],
                cwd=trial_dir,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            time.sleep(delay)
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=30)

            rc_v, out_v, err_v = run_script(exe, trial_dir, "verify.enlngdb", verify_script)
            if rc_v != 0 or is_crash_exit(rc_v):
                failures.append((idx, delay, "verify_failed", rc_v, out_v[-200:], short_err(err_v)))
                continue
            vals = parse_cells(out_v)
            if len(vals) != 6:
                failures.append((idx, delay, "bad_cell_count", vals))
                continue
            cnt = int(vals[0])
            min_id = int(vals[1])
            max_id = int(vals[2])
            sum_val = int(vals[3])
            scan_cnt = int(vals[4])
            scan_sum = int(vals[5])
            expected_sum = cnt * (cnt + 1) // 2 * 10
            if not (
                cnt >= 500
                and cnt <= 4500
                and cnt % 250 == 0
                and min_id == 1
                and max_id == cnt
                and sum_val == expected_sum
                and scan_cnt == cnt
                and scan_sum == expected_sum
            ):
                failures.append((idx, delay, "integrity_mismatch", vals, expected_sum))
                continue

            # Also verify a follow-up write still works cleanly after abrupt kill (lock recovery)
            followup_script = (
                "type enlngdb\n"
                "use database killdb\n"
                'insert into t values (99999, "after-kill", 1)\n'
                "find name from t where id is 99999\n"
            )
            rc_f, out_f, err_f = run_script(exe, trial_dir, "followup.enlngdb", followup_script)
            if rc_f != 0 or is_crash_exit(rc_f) or parse_cells(out_f) != ["after-kill"]:
                failures.append((idx, delay, "followup_failed", rc_f, out_f[-200:], short_err(err_f)))
                continue
            observed_counts.append(cnt)

        # Also test a large single uncheckpointed batch (4000 rows saved once at exit) killed mid-flight
        big_single_script = (
            "type enlngdb\n"
            "use database killdb\n"
            + make_insert_batches(501, 4500, "single", chunk_size=500, save_target=None)
        )
        for idx, delay in enumerate([0.01, 0.04, 0.12]):
            trial_dir = os.path.join(tmp, f"single_{idx}")
            os.makedirs(trial_dir, exist_ok=True)
            with open(os.path.join(trial_dir, "killdb.edb"), "wb") as f:
                f.write(baseline_bytes)
            with open(os.path.join(trial_dir, "heavy_single.enlngdb"), "w", encoding="utf-8") as f:
                f.write(big_single_script)
            proc = subprocess.Popen(
                [exe, "heavy_single.enlngdb"],
                cwd=trial_dir,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            time.sleep(delay)
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=30)
            rc_v, out_v, err_v = run_script(exe, trial_dir, "verify.enlngdb", verify_script)
            vals = parse_cells(out_v)
            if rc_v != 0 or is_crash_exit(rc_v) or vals not in (
                ["500", "1", "500", str(expected_500_sum), "500", str(expected_500_sum)],
                ["4500", "1", "4500", str(4500 * 4501 // 2 * 10), "4500", str(4500 * 4501 // 2 * 10)],
            ):
                failures.append(("single", idx, delay, rc_v, vals, err_v[-200:]))

        check(f"mid-write hard kill across {len(timings) + 3} timings: zero crashes, zero partial rows (counts={observed_counts})",
              not failures, failures[:3])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def test_v5_checksum_tamper(exe):
    """Flip bytes across (a) header, (b) row payload, (c) stored index, and (d) .edb-wal."""
    tmp = tempfile.mkdtemp(prefix="enlngdb_v5_")
    try:
        # Build 600 rows (3 CRC blocks of 256 rows, > Q_IDX_MIN_ROWS=48 for stored indexes)
        setup_script = (
            "type enlngdb\n"
            "use database tamper\n"
            "create table t with id integer primary key, name text, val integer\n"
            + make_insert_batches(1, 600, "row", chunk_size=300)
        )
        rc, out, err = run_script(exe, tmp, "setup.enlngdb", setup_script)
        edb_path = os.path.join(tmp, "tamper.edb")
        good = open(edb_path, "rb").read()
        check("V5 tamper setup: valid V5 database created",
              rc == 0 and good[:14] == b"ENLNG_C_EDB_V5" and good[-16:] == b"ENLNG_EDB_END_V4",
              (rc, good[:16], good[-16:]))

        layout = v5_layout(good)
        read_all_q = (
            "type enlngdb\n"
            "use database tamper\n"
            "find count(*), sum(val) from t where val >= 0\n"
        )
        point_q = (
            "type enlngdb\n"
            "use database tamper\n"
            "find name from t where id is 5\n"
            "find count(*) from t where id between 10 and 50\n"
        )

        # (a) Header & metadata region tamper
        header_offsets = [
            ("magic_main", 5),
            ("magic_tail", 14),
            ("db_name", 20),
            ("file_id", 16 + 64 + 3),
            ("table_meta", layout["table_meta_end"] - 10),
            ("meta_crc", layout["meta_crc_at"] + 1),
            ("end_mark", layout["end_mark_at"] + 5),
        ]
        for label, off in header_offsets:
            bad = bytearray(good)
            bad[off] ^= 0x5A
            open(edb_path, "wb").write(bytes(bad))
            rc, out, err = run_script(exe, tmp, f"hdr_{label}.enlngdb", read_all_q)
            preserved = open(edb_path, "rb").read() == bytes(bad)
            check(f"V5 tamper (a) header [{label}]: non-zero error exit, zero crash, file untouched",
                  rc != 0 and not is_crash_exit(rc) and preserved and ("not a database" in out + err or "newer version" in out + err),
                  (rc, out[-200:], err[-200:]))

        # (b) Row payload region tamper (flip a byte inside row string data, row offsets, and row CRC array)
        open(edb_path, "wb").write(good)
        row_target = good.find(b"row-00300")
        assert row_target > layout["rows_at"]
        row_cases = [
            ("row_string_byte", row_target + 8, "find name from t where id is 300\n"),
            ("row_string_byte_scan", row_target + 8, "find count(*), sum(val) from t where val >= 0\n"),
            ("row_offset_table", layout["offs_at"] + 12, "find count(*), sum(val) from t where val >= 0\n"),
            ("row_block_crc", layout["sums_at"] + 4, "find count(*), sum(val) from t where val >= 0\n"),
        ]
        for label, off, stmt in row_cases:
            bad = bytearray(good)
            bad[off] ^= 0x01
            open(edb_path, "wb").write(bytes(bad))
            rc, out, err = run_script(exe, tmp, f"row_{label}.enlngdb", "type enlngdb\nuse database tamper\n" + stmt)
            preserved = open(edb_path, "rb").read() == bytes(bad)
            check(f"V5 tamper (b) row payload [{label}]: non-zero error exit, zero crash, no wrong data",
                  rc != 0 and not is_crash_exit(rc) and preserved and "damaged" in err and "row-00301" not in out,
                  (rc, out[-200:], err[-200:]))

        # (c) Stored index region tamper
        # c1: structural stored-index header/counts tamper -> non-zero error exit
        bad_idx_hdr = bytearray(good)
        bad_idx_hdr[layout["idx_at"]] ^= 0x05  # corrupt nidx count
        open(edb_path, "wb").write(bytes(bad_idx_hdr))
        rc, out, err = run_script(exe, tmp, "idx_hdr.enlngdb", point_q)
        check("V5 tamper (c1) stored index header/count: non-zero error exit, zero crash",
              rc != 0 and not is_crash_exit(rc) and open(edb_path, "rb").read() == bytes(bad_idx_hdr),
              (rc, out[-200:], err[-200:]))

        # c2: stored index entry & idx_crc tamper -> detected on stderr, verified row fallback with exact answers
        for label, off in [("idx_entry", layout["idx_at"] + 20), ("idx_crc", layout["idx_crc_at"] + 1)]:
            bad_idx = bytearray(good)
            bad_idx[off] ^= 0xFF
            open(edb_path, "wb").write(bytes(bad_idx))
            rc, out, err = run_script(exe, tmp, f"{label}.enlngdb", point_q)
            c = parse_cells(out)
            detected = ("indexes kept in the file" in err and "damaged" in err)
            check(f"V5 tamper (c2) stored index [{label}]: corruption detected on stderr, zero wrong data, zero crash",
                  not is_crash_exit(rc) and detected and (rc != 0 or c == ["row-00005", "41"]),
                  (rc, c, err[-200:]))

        # (d) .edb-wal recovery log tamper
        open(edb_path, "wb").write(good)
        wal_path = edb_path + "-wal"
        wal_make = (
            "type enlngdb\n"
            "use database tamper\n"
            'update t set name = "wal-updated" where id is 5\n'
            'insert into t values (601, "wal-added", 6010)\n'
        )
        rc_w, out_w, err_w = run_script(exe, tmp, "wal_make.enlngdb", wal_make)
        good_wal = open(wal_path, "rb").read() if os.path.exists(wal_path) else b""
        check("V5 tamper setup: valid .edb-wal created",
              rc_w == 0 and len(good_wal) >= 68 and good_wal[:16] == b"ENLNG_EDB_WAL_V1",
              (rc_w, len(good_wal), out_w[-200:], short_err(err_w)))

        if len(good_wal) >= 68:
            wal_offsets = [
                ("wal_magic", 4),
                ("wal_file_id", 20),
                ("wal_payload", 40),
                ("wal_sha256", len(good_wal) - 10),
            ]
            for label, off in wal_offsets:
                bad_wal = bytearray(good_wal)
                bad_wal[off] ^= 0x20
                open(wal_path, "wb").write(bytes(bad_wal))
                rc, out, err = run_script(exe, tmp, f"{label}.enlngdb", point_q)
                preserved = open(wal_path, "rb").read() == bytes(bad_wal)
                check(f"V5 tamper (d) WAL [{label}]: non-zero error exit, zero crash, WAL untouched",
                      rc != 0 and not is_crash_exit(rc) and preserved and "damaged" in out + err and "wal-updated" not in out,
                      (rc, out[-200:], short_err(err)))

            # Truncated WAL must also fail cleanly
            open(wal_path, "wb").write(good_wal[:32])
            rc, out, err = run_script(exe, tmp, "wal_trunc.enlngdb", point_q)
            check("V5 tamper (d) truncated WAL: non-zero error exit, zero crash",
                  rc != 0 and not is_crash_exit(rc) and "damaged" in out + err,
                  (rc, out[-200:], short_err(err)))
        else:
            check("V5 tamper (d) WAL suite skipped due to setup failure", False, "good_wal missing/too short")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def test_truncated_and_garbage_files(exe):
    """Feed 0-byte, 10-byte, half-truncated, and random-binary .edb files to enlngdb."""
    tmp = tempfile.mkdtemp(prefix="enlngdb_junk_")
    try:
        # Create a valid reference V5 .edb
        rc, out, err = run_script(
            exe, tmp, "ref.enlngdb",
            "type enlngdb\nuse database refdb\ncreate table t with id integer primary key, name text, val integer\n"
            + make_insert_batches(1, 60, "ref", chunk_size=60),
        )
        assert rc == 0, (rc, out, err)
        valid_edb = open(os.path.join(tmp, "refdb.edb"), "rb").read()
        target_edb = os.path.join(tmp, "bad.edb")
        query_script = "type enlngdb\nuse database bad\nfind count(*) from t\n"

        # 1. 0-byte .edb (both querying missing table and restoring from 0-byte file)
        open(target_edb, "wb").close()
        rc, out, err = run_script(exe, tmp, "q_zero.enlngdb", query_script)
        check("truncated/garbage: 0-byte .edb query fails cleanly (non-zero, zero crash)",
              rc != 0 and not is_crash_exit(rc), (rc, out[-200:], err[-200:]))
        rc_r, out_r, err_r = run_script(
            exe, tmp, "r_zero.enlngdb",
            'type enlngdb\nuse database refdb\nrestore database from "bad.edb" confirmed\n',
        )
        check("truncated/garbage: 0-byte .edb restore fails cleanly (non-zero, zero crash)",
              rc_r != 0 and not is_crash_exit(rc_r), (rc_r, out_r[-200:], err_r[-200:]))

        # 2. 10-byte .edb (prefix of valid & arbitrary 10 bytes)
        for label, payload in [("10byte_prefix", valid_edb[:10]), ("10byte_junk", b"0123456789")]:
            open(target_edb, "wb").write(payload)
            rc, out, err = run_script(exe, tmp, f"q_{label}.enlngdb", query_script)
            check(f"truncated/garbage: {label} fails cleanly (non-zero, zero crash)",
                  rc != 0 and not is_crash_exit(rc) and open(target_edb, "rb").read() == payload,
                  (rc, out[-200:], err[-200:]))

        # 3. Half-truncated and strategic cut points
        cuts = [
            ("16byte_magic_only", valid_edb[:16]),
            ("24byte_mid_header", valid_edb[:24]),
            ("half_truncated", valid_edb[: len(valid_edb) // 2]),
            ("missing_last_17", valid_edb[:-17]),
            ("missing_last_1", valid_edb[:-1]),
        ]
        for label, payload in cuts:
            open(target_edb, "wb").write(payload)
            rc, out, err = run_script(exe, tmp, f"q_{label}.enlngdb", query_script)
            check(f"truncated/garbage: {label} fails cleanly (non-zero, zero crash)",
                  rc != 0 and not is_crash_exit(rc) and open(target_edb, "rb").read() == payload,
                  (rc, out[-200:], err[-200:]))

        # 4. Random binary garbage (pure random + adversarial magic-prefixed random)
        rng = random.Random(20261202)
        rand_cases = [
            ("random_256", bytes(rng.getrandbits(8) for _ in range(256))),
            ("random_4096", bytes(rng.getrandbits(8) for _ in range(4096))),
            ("v5_magic_random", b"ENLNG_C_EDB_V5\x00\x00" + bytes(rng.getrandbits(8) for _ in range(512))),
            ("v5_magic_random_endmark", b"ENLNG_C_EDB_V5\x00\x00" + bytes(rng.getrandbits(8) for _ in range(512)) + b"ENLNG_EDB_END_V4"),
            ("v2_magic_random", b"ENLNG_C_EDB_V2\x00\x00" + bytes(rng.getrandbits(8) for _ in range(512))),
            ("enc_magic_random", b"ENLNG_C_EDB_ENC1" + bytes(rng.getrandbits(8) for _ in range(512))),
        ]
        for label, payload in rand_cases:
            open(target_edb, "wb").write(payload)
            rc, out, err = run_script(exe, tmp, f"q_{label}.enlngdb", query_script)
            check(f"truncated/garbage: {label} fails cleanly (non-zero, zero crash)",
                  rc != 0 and not is_crash_exit(rc) and open(target_edb, "rb").read() == payload,
                  (rc, out[-200:], err[-200:]))

        # 5. Parser deep-paren stack-overflow regression (@enlng-fuzzer reproducers)
        for label, q in [
            ("deep_parens_2000", "type enlngdb\nfind all from t where " + "(" * 2000 + "id == 1" + ")" * 2000 + ";\n"),
            ("unclosed_parens_2000", "type enlngdb\nfind all from t where " + "(" * 2000 + "id == 1;\n"),
        ]:
            rc, out, err = run_script(exe, tmp, f"q_{label}.enlngdb", q)
            check(f"parser recursion guard [{label}]: non-zero error exit, zero stack overflow",
                  rc != 0 and not is_crash_exit(rc) and "too deeply nested" in out + err,
                  (rc, out[-200:], err[-200:]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    exe = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_EXE
    exe = os.path.abspath(exe)
    if not os.path.isfile(exe):
        print(f"ERROR: enlngdb executable not found: {exe}", file=sys.stderr)
        return 2

    print(f"Testing enlngdb binary: {exe}")
    test_mid_write_hard_kill(exe)
    test_v5_checksum_tamper(exe)
    test_truncated_and_garbage_files(exe)
    print(f"\n{passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
