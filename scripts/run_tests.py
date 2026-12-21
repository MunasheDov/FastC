#!/usr/bin/env python3
"""Parallel FastC test & gate runner with spreadsheet-ready timing history (test_timings.tsv).

Usage:
  python3 scripts/run_tests.py [--jobs N] [--only target1,target2] [--no-build] [--no-log]
                               [--tsv test_timings.tsv] [--timeout 45]
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_TSV = ROOT / "test_timings.tsv"
TSV_HEADER = "timestamp\tgit_sha\tdirty\tjobs\ttarget\twall_ms\tstatus\n"
GATE_JOBS = str(max(1, os.cpu_count() or 4))

def find_tcc_dir():
    cache_path = ROOT / "build" / "native" / "CMakeCache.txt"
    if cache_path.exists():
        try:
            for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
                if line.startswith("FASTC_TCC_DIR:"):
                    val = line.split("=", 1)[1].strip()
                    if val and Path(val).is_dir():
                        return val
        except OSError:
            pass
    for candidate in (Path.home() / ".local" / "lib" / "tcc", Path("/usr/lib/x86_64-linux-gnu/tcc"), Path("/usr/lib/tcc")):
        if (candidate / "bcheck.o").exists():
            return str(candidate)
    return str(Path.home() / ".local" / "lib" / "tcc")


def test_modules_cmd():
    tcc_dir = find_tcc_dir()
    script = "\n".join([
        "./build/module-probe",
        "FASTC_PROBE_DEMO=1 timeout 10 ./build/module-probe",
        f'FASTC_PROBE_DEMO=1 FASTC_BOUNDS_OBJECT="{tcc_dir}/bcheck.o" FASTC_BACKTRACE_OBJECT="{tcc_dir}/bt-exe.o" timeout 10 ./build/module-probe --bounds',
        f'FASTC_BOUNDS_OBJECT="{tcc_dir}/bcheck.o" FASTC_BACKTRACE_OBJECT="{tcc_dir}/bt-exe.o" ./build/module-probe --bounds',
        f'rc=0; FASTC_BOUNDS_OBJECT="{tcc_dir}/bcheck.o" FASTC_BACKTRACE_OBJECT="{tcc_dir}/bt-exe.o" FASTC_PROBE_FAULT=stack ./build/module-probe --bounds || rc=$?; test $rc -eq 75',
        f'rc=0; FASTC_BOUNDS_OBJECT="{tcc_dir}/bcheck.o" FASTC_BACKTRACE_OBJECT="{tcc_dir}/bt-exe.o" FASTC_PROBE_FAULT=state ./build/module-probe --bounds || rc=$?; test $rc -eq 75',
    ])
    return ["sh", "-ec", script]


# Ordered longest-first so parallel workers pack tightly with minimal tail idle time.
PARALLEL_TARGETS = [
    ("test-musicplayer-core",  ["python3", "tests/musicplayer_test.py", "--shard", "core"]),
    ("test-musicplayer-media", ["python3", "tests/musicplayer_test.py", "--shard", "media"]),
    ("test-musicplayer-tags",  ["python3", "tests/musicplayer_test.py", "--shard", "tags"]),
    ("test-project",           ["python3", "tests/project_test.py"]),
    ("test-recovery",          ["python3", "tests/recovery_test.py"]),
    ("gate:layout",            ["python3", "scripts/verify_gates.py", "--only", "layout", "--jobs", GATE_JOBS]),
    ("test-plugins",           ["python3", "tests/multi_plugin_test.py"]),
    ("test-updater",           ["python3", "tests/updater_test.py"]),
    ("gate:style",             ["python3", "scripts/verify_gates.py", "--only", "style", "--jobs", GATE_JOBS]),
    ("gate:cross",             ["python3", "scripts/verify_gates.py", "--only", "cross", "--jobs", GATE_JOBS]),
    ("gate:clang",             ["python3", "scripts/verify_gates.py", "--only", "clang", "--jobs", GATE_JOBS]),
    ("gate:stale",             ["python3", "scripts/verify_gates.py", "--only", "stale", "--jobs", "1"]),
    ("test-modules",           test_modules_cmd()),
    ("test-prof",              ["./build/prof-test", "./bin/prof_dump"]),
    ("test-decisions",         ["./build/decisions-test", "."]),
    ("test-schema",            ["./build/schema-test"]),
    ("test-ui",                ["./build/ui-test"]),
    ("test-widgets",           ["./build/widgets-test"]),
    ("test-sw-render",         ["./build/sw-render-test"]),
    ("test-scratch",           ["./build/scratch-test"]),
    ("test-treemap",           ["./build/treemap-test"]),
    ("test-render",            ["./build/guest-render-test"]),
    ("test-recovery-c",        ["./build/recovery-fault-test"]),
    ("gate:contracts",         ["python3", "scripts/verify_gates.py", "--only", "contracts", "--jobs", "1"]),
    ("test-musicplayer-standalone", ["./bin/fc_standalone_test"]),
    ("test-musicplayer-metadata", ["./build/metadata-test"]),
    ("test-musicplayer-library", ["./build/library-test"]),
    ("test-musicplayer-pcm", ["./bin/fc_pcm"]),
    ("test-scenarios-demo", ["./bin/fc_scenarios", "--group", "demo"]),
    ("test-scenarios-musicplayer", ["./bin/fc_scenarios", "--group", "musicplayer"]),
]

PERF_TARGET = ("gate:perf", ["python3", "scripts/verify_gates.py", "--only", "perf", "--jobs", "1"])


def git_info():
    try:
        sha = subprocess.check_output(
            ["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, text=True, stderr=subprocess.DEVNULL
        ).strip()
    except Exception:
        sha = "unknown"
    try:
        dirty = 1 if subprocess.check_output(
            ["git", "status", "--porcelain"], cwd=ROOT, text=True, stderr=subprocess.DEVNULL
        ).strip() else 0
    except Exception:
        dirty = 0
    return sha, dirty


def load_prev_timings(tsv_path):
    """Return {target: wall_ms} from the most recent recorded run in test_timings.tsv."""
    if not tsv_path.exists():
        return {}
    prev = {}
    last_ts = None
    try:
        lines = tsv_path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return {}
    for line in lines[1:]:
        parts = line.split("\t")
        if len(parts) < 7:
            continue
        ts, target, wall_ms = parts[0], parts[4], parts[5]
        if last_ts is not None and ts != last_ts:
            prev = {}
        last_ts = ts
        try:
            prev[target] = float(wall_ms)
        except ValueError:
            pass
    return prev


def append_timings(tsv_path, timestamp, sha, dirty, jobs, rows):
    write_header = not tsv_path.exists() or tsv_path.stat().st_size == 0
    with open(tsv_path, "a", encoding="utf-8") as f:
        if write_header:
            f.write(TSV_HEADER)
        for target, wall_ms, status in rows:
            f.write(f"{timestamp}\t{sha}\t{dirty}\t{jobs}\t{target}\t{wall_ms:.1f}\t{status}\n")


def run_cmd(name, cmd, timeout_s):
    t0 = time.monotonic()
    env = os.environ.copy()
    if name != "gate:clang":
        env["FASTC_NO_CLANG"] = "1"
    proc = subprocess.Popen(
        cmd,
        cwd=ROOT,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    )
    timed_out = False
    try:
        stdout, stderr = proc.communicate(timeout=timeout_s)
        rc = proc.returncode
    except subprocess.TimeoutExpired:
        timed_out = True
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except OSError:
            pass
        try:
            stdout, stderr = proc.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
            stdout, stderr = proc.communicate()
        rc = 124
    finally:
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except OSError:
            pass

    wall_ms = (time.monotonic() - t0) * 1000.0
    status = "TIMEOUT" if timed_out else ("PASS" if rc == 0 else f"FAIL({rc})")
    return {
        "name": name,
        "wall_ms": wall_ms,
        "status": status,
        "ok": (rc == 0 and not timed_out),
        "stdout": stdout,
        "stderr": stderr,
    }


def fmt_delta(cur_ms, prev_ms):
    if prev_ms is None:
        return ""
    diff = cur_ms - prev_ms
    if abs(diff) < 5.0:
        return "  ~0 ms"
    sign = "+" if diff > 0 else ""
    return f"{sign}{diff:5.0f} ms"


def main():
    parser = argparse.ArgumentParser(description="Run FastC test suite in parallel and log timings.")
    parser.add_argument("--jobs", type=int, default=max(1, os.cpu_count() or 4), help="Parallel workers")
    parser.add_argument("--only", default="", help="Comma-separated target subset")
    parser.add_argument("--no-build", action="store_true", help="Skip `make build-tests` step")
    parser.add_argument("--no-log", action="store_true", help="Do not append to test_timings.tsv")
    parser.add_argument("--tsv", default=str(DEFAULT_TSV), help="Timing TSV file path")
    parser.add_argument("--timeout", type=float, default=45.0, help="Per-target timeout in seconds")
    args = parser.parse_args()

    jobs = max(1, args.jobs)
    tsv_path = Path(args.tsv)
    prev = load_prev_timings(tsv_path)
    all_target_names = [PERF_TARGET[0]] + [name for name, _ in PARALLEL_TARGETS]

    only = None
    if args.only:
        only = [s.strip() for s in args.only.split(",") if s.strip()]
        bad = [s for s in only if s not in all_target_names]
        if bad:
            print(f"ERR unknown target(s): {', '.join(bad)}", file=sys.stderr)
            print(f"Valid: {', '.join(all_target_names)}", file=sys.stderr)
            return 2

    t_total_start = time.monotonic()
    results = []

    # Phase 1: Parallel incremental build of all binaries via CMake + Ninja.
    if not args.no_build:
        native_dir = ROOT / "build" / "native"
        if not (native_dir / "build.ninja").exists():
            preset = "native" if subprocess.run(
                ["sh", "-c", "command -v clang >/dev/null 2>&1"]
            ).returncode == 0 else "native-cc"
            cfg_res = run_cmd("cmake-configure", ["cmake", "--preset", preset], timeout_s=60.0)
            results.append(cfg_res)
            if not cfg_res["ok"]:
                print(f"[FAIL] cmake-configure ({cfg_res['wall_ms']:.0f} ms)")
                if cfg_res["stdout"]:
                    print(cfg_res["stdout"][-2000:])
                if cfg_res["stderr"]:
                    print(cfg_res["stderr"][-2000:], file=sys.stderr)
                return 1
        build_res = run_cmd(
            "build-tests",
            ["cmake", "--build", str(native_dir), "--target", "build_tests", "-j", str(jobs)],
            timeout_s=max(args.timeout, 120.0),
        )
        results.append(build_res)
        if not build_res["ok"]:
            print(f"[FAIL] build-tests ({build_res['wall_ms']:.0f} ms)")
            if build_res["stdout"]:
                print(build_res["stdout"][-2000:])
            if build_res["stderr"]:
                print(build_res["stderr"][-2000:], file=sys.stderr)
            return 1

    # Phase 2: Run latency-sensitive perf gate on idle cores before parallel load.
    if only is None or PERF_TARGET[0] in only:
        results.append(run_cmd(PERF_TARGET[0], PERF_TARGET[1], timeout_s=args.timeout))

    # Phase 3: Run all remaining test & gate targets in parallel.
    selected_par = [item for item in PARALLEL_TARGETS if only is None or item[0] in only]
    if jobs > 1 and len(selected_par) > 1:
        with ThreadPoolExecutor(max_workers=min(jobs, len(selected_par))) as pool:
            futs = [pool.submit(run_cmd, name, cmd, args.timeout) for name, cmd in selected_par]
            for fut in futs:
                results.append(fut.result())
    else:
        for name, cmd in selected_par:
            results.append(run_cmd(name, cmd, args.timeout))

    total_wall_ms = (time.monotonic() - t_total_start) * 1000.0
    cpu_sum_ms = sum(r["wall_ms"] for r in results)
    max_ms = max((r["wall_ms"] for r in results), default=1.0)
    failures = [r for r in results if not r["ok"]]

    # Print Tufte-clean summary table ordered slowest-first (with build-tests pinned at top).
    build_rows = [r for r in results if r["name"] == "build-tests"]
    test_rows = sorted([r for r in results if r["name"] != "build-tests"], key=lambda r: -r["wall_ms"])
    ordered = build_rows + test_rows

    print(f"FastC Test Suite (jobs={jobs})")
    print(f"{'Target':<18} {'Wall':>8}  {'Delta':>9}  {'Status':<8}  Profile")
    print("-" * 68)
    for r in ordered:
        bar_n = max(1, int(round(20.0 * r["wall_ms"] / max(1.0, max_ms))))
        bar = "#" * bar_n
        delta = fmt_delta(r["wall_ms"], prev.get(r["name"]))
        print(f"{r['name']:<18} {r['wall_ms']:6.0f} ms  {delta:>9}  {r['status']:<8}  {bar}")
    print("-" * 68)
    tot_delta = fmt_delta(total_wall_ms, prev.get("TOTAL"))
    speedup = cpu_sum_ms / total_wall_ms if total_wall_ms > 0 else 1.0
    print(
        f"{'TOTAL':<18} {total_wall_ms:6.0f} ms  {tot_delta:>9}  "
        f"{'FAIL' if failures else 'PASS':<8}  "
        f"(sum {cpu_sum_ms/1000.0:.2f}s, {speedup:.2f}x parallel)"
    )

    if not args.no_log:
        sha, dirty = git_info()
        ts = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        log_rows = [(r["name"], r["wall_ms"], r["status"]) for r in ordered]
        log_rows.append(("TOTAL", total_wall_ms, "FAIL" if failures else "PASS"))
        append_timings(tsv_path, ts, sha, dirty, jobs, log_rows)
        print(f"Logged timings -> {tsv_path.relative_to(ROOT) if tsv_path.is_relative_to(ROOT) else tsv_path}")

    if failures:
        print(f"\nFAILURES ({len(failures)}):")
        for r in failures:
            print(f"=== {r['name']} [{r['status']}] ===")
            tail = (r["stdout"] + "\n" + r["stderr"]).strip().splitlines()[-25:]
            for ln in tail:
                print("  " + ln)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
