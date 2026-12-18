#!/usr/bin/env python3
"""Programmatic headless verification gates for FastC and ManagerC.

Runs five agent-facing gates without requiring a window or manual inspection:
  1. layout    - duplicate sibling keys, out-of-viewport widgets/text, overlapping labels
  2. stale     - interactive clicks must visibly change the DrawStream hash on frame 1
  3. perf      - Spall trace latency budgets verified by bin/prof_dump
  4. clang     - async clang static check reports zero errors on tested apps
  5. contracts - ManagerC unresolved redirects/explain check and .managerc_contracts integrity

Usage:
  python3 scripts/verify_gates.py [--repo .] [--only layout,stale,perf,clang,contracts]
                                  [--budget-scale 1.0] [--skip-redirects]
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
FASTC_BIN = ROOT / "bin/fastc"
PROF_DUMP_BIN = ROOT / "bin/prof_dump"


class HeadlessSession:
    def __init__(self, app_dir, size="1280x800", env=None, work_dir=None):
        self.app_dir = str(app_dir)
        self.work_dir = Path(work_dir) if work_dir else Path(tempfile.mkdtemp(prefix="fastc-gate-"))
        self._owns_work_dir = work_dir is None
        self.log_path = self.work_dir / "host.log"
        self.status_path = self.work_dir / "status.log"
        self.log_file = open(self.log_path, "wb")
        parent, child = socket.socketpair()
        self.sock = parent
        self.buf = b""
        proc_env = dict(os.environ)
        proc_env["XDG_STATE_HOME"] = str(self.work_dir / "xdg_state")
        proc_env["XDG_CONFIG_HOME"] = str(self.work_dir / "xdg_config")
        if env:
            proc_env.update(env)
        args = [
            str(FASTC_BIN),
            "--app", self.app_dir,
            "--size", size,
            "--headless",
            "--no-watch",
            "--stdio",
            "--split",
            "--status-out", str(self.status_path),
        ]
        self.proc = subprocess.Popen(
            args,
            cwd=ROOT,
            stdin=child,
            stdout=subprocess.PIPE,
            stderr=self.log_file,
            env=proc_env,
            start_new_session=True,
        )
        child.close()

    def cmd(self, text, timeout=15.0):
        self.sock.sendall((text + "\n").encode())
        deadline = time.monotonic() + timeout
        while b"\nEND\n" not in self.buf:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"timeout waiting for reply to {text!r}")
            ready, _, _ = select.select([self.proc.stdout], [], [], remaining)
            if not ready:
                raise TimeoutError(f"timeout waiting for reply to {text!r}")
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError(f"unexpected EOF on {text!r}; stderr:\n{self.stderr_tail()}")
            self.buf += chunk
        reply, self.buf = self.buf.split(b"\nEND\n", 1)
        return reply.decode("utf-8", errors="replace")

    def ok(self, text, timeout=15.0):
        reply = self.cmd(text, timeout=timeout)
        if not reply.startswith("OK"):
            raise AssertionError(f"{text!r} failed:\n{reply}")
        return reply

    def stderr_tail(self):
        self.log_file.flush()
        try:
            data = self.log_path.read_text(errors="replace")
            return "\n".join(data.splitlines()[-20:])
        except OSError:
            return ""

    def close(self):
        try:
            if self.proc.poll() is None:
                self.cmd("host_stop", timeout=3.0)
                self.proc.wait(timeout=5.0)
        except Exception:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait(timeout=3.0)
        finally:
            try:
                os.killpg(self.proc.pid, signal.SIGTERM)
            except OSError:
                pass
            try:
                self.sock.close()
            except OSError:
                pass
            try:
                self.proc.stdout.close()
            except OSError:
                pass
            try:
                self.log_file.close()
            except OSError:
                pass
            if self._owns_work_dir:
                shutil.rmtree(self.work_dir, ignore_errors=True)


def parse_hash(reply):
    match = re.search(r"hash=(0x[0-9a-fA-F]+)", reply)
    if not match:
        raise AssertionError(f"missing hash in reply: {reply!r}")
    return match.group(1)


def parse_audit(reply):
    first = reply.splitlines()[0] if reply else ""
    fields = dict(re.findall(r"(\w+)=([^\s]+)", first))
    issues = [line for line in reply.splitlines()[1:] if line.startswith("ISSUE ")]
    return int(fields.get("issues", "-1")), fields, issues


def wait_managerc_ready(session, timeout=8.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        session.ok("step 1")
        tree = session.ok("project tree")
        if "scanning=0" in tree:
            return
        time.sleep(0.03)


def _layout_small_app(app_name):
    s = HeadlessSession(f"apps/{app_name}", size="1280x800")
    try:
        s.ok("step 2")
        count, fields, issues = parse_audit(s.ok("audit layout"))
        label = f"layout:{app_name}@1280x800"
        if count != 0:
            return ([(label, f"issues={count} (dup={fields.get('duplicates')} w_oob={fields.get('widget_oob')} t_oob={fields.get('text_oob')} clipped={fields.get('text_clipped')} overlaps={fields.get('text_overlaps')})", issues)], [])
        return ([], [f"{label} (widgets={fields.get('widgets')}, text={fields.get('text_runs')})"])
    finally:
        s.close()


def _layout_managerc(size):
    failures = []
    checks = []
    s = HeadlessSession("apps/managerc", size=size)
    try:
        wait_managerc_ready(s)
        states = [("default", [])]
        if size == "1280x800":
            states.extend([
                ("tabbed_pane", ["input click-widget p0_new_tab", "step 2"]),
                ("floating_pane", ["input click-widget p0_float", "step 2"]),
                ("color_dropdown", ["input click-widget p1_close", "step 1", "input click-widget color_mode", "step 2"]),
                ("source_open", ["input key esc", "step 1", "project select host/main.c", "step 2", "input click-widget p0_split_h", "step 2", "input click-widget p2_view", "step 1", "input click-widget p2_view:Source", "step 2"]),
                ("inbox_open", ["input click-widget decisions_toggle", "step 2"]),
                ("palette_open", ["input keydown ctrl", "input keydown shift", "input key p", "step 2", "input keyup shift", "input keyup ctrl"]),
                ("options_open", ["input key esc", "step 1", "input click-widget options_toggle", "step 2"]),
                ("recorder_open", ["input key esc", "step 1", "input click-widget p2_view", "step 1", "input click-widget p2_view:Recorder", "step 2"]),
                ("graph_open", ["project history-sync", "step 1", "input click-widget p2_view", "step 1", "input click-widget p2_view:Graph", "step 2"]),
            ])
        else:
            states.extend([
                ("options_open", ["input click-widget options_toggle", "step 2"]),
            ])
        for state_name, cmds in states:
            for c in cmds:
                s.ok(c)
            count, fields, issues = parse_audit(s.ok("audit layout"))
            label = f"layout:managerc/{state_name}@{size}"
            if count != 0:
                failures.append((label, f"issues={count} (dup={fields.get('duplicates')} w_oob={fields.get('widget_oob')} t_oob={fields.get('text_oob')} clipped={fields.get('text_clipped')} overlaps={fields.get('text_overlaps')})", issues))
            else:
                checks.append(f"{label} (widgets={fields.get('widgets')}, text={fields.get('text_runs')})")
    finally:
        s.close()
    return failures, checks


def gate_layout(jobs=1):
    failures = []
    checks = []
    tasks = [
        *[lambda a=a: _layout_small_app(a) for a in ("demo", "features", "controlpad", "tetris")],
        *[lambda sz=sz: _layout_managerc(sz) for sz in ("1280x800", "1040x700")],
    ]
    if jobs > 1:
        with ThreadPoolExecutor(max_workers=min(jobs, len(tasks))) as pool:
            for f, c in pool.map(lambda fn: fn(), tasks):
                failures.extend(f)
                checks.extend(c)
    else:
        for fn in tasks:
            f, c = fn()
            failures.extend(f)
            checks.extend(c)
    return failures, checks


def gate_stale_frames():
    failures = []
    checks = []

    cases = [
        ("apps/demo", "increment"),
        ("apps/features", "count"),
    ]
    for app_dir, widget_key in cases:
        s = HeadlessSession(app_dir, size="1280x800")
        try:
            s.ok("step 2")
            h0 = parse_hash(s.ok("dump layout hash"))
            s.ok(f"input click-widget {widget_key}")
            s.ok("step 1")
            h1 = parse_hash(s.ok("dump layout hash"))
            label = f"stale:{Path(app_dir).name}/{widget_key}"
            if h0 == h1:
                failures.append((label, f"frame-1 DrawStream hash unchanged ({h0}) after clicking {widget_key}", []))
            else:
                checks.append(f"{label} ({h0[:10]}->{h1[:10]})")
        finally:
            s.close()

    s = HeadlessSession("apps/managerc", size="1280x800")
    try:
        wait_managerc_ready(s)
        for widget_key in ("wrappers_toggle", "decisions_toggle", "options_toggle", "p0_tm_more"):
            h0 = parse_hash(s.ok("dump layout hash"))
            s.ok(f"input click-widget {widget_key}")
            s.ok("step 1")
            h1 = parse_hash(s.ok("dump layout hash"))
            label = f"stale:managerc/{widget_key}"
            if h0 == h1:
                failures.append((label, f"frame-1 DrawStream hash unchanged ({h0}) after clicking {widget_key}", []))
            else:
                checks.append(f"{label} ({h0[:10]}->{h1[:10]})")
    finally:
        s.close()

    return failures, checks


def gate_perf(budget_scale):
    failures = []
    checks = []
    with tempfile.TemporaryDirectory(prefix="fastc-gate-prof-") as td:
        trace_path = Path(td) / "managerc.spall"
        s = HeadlessSession(
            "apps/managerc",
            size="1280x800",
            env={"FASTC_PROF_PATH": str(trace_path), "FASTC_NO_PROF": "0", "FASTC_NO_CLANG": "1"},
        )
        try:
            wait_managerc_ready(s)
            # Warm treemap stepping + large 256 KiB source file click + tokenize + index.
            s.ok("step 5")
            s.ok("input click-widget wrappers_toggle")
            s.ok("step 3")
            s.ok("input click-widget wrappers_toggle")
            s.ok("step 3")
            s.ok("input click-widget p0_new_tab")
            s.ok("step 2")
            s.ok("project select third_party/stb/stb_truetype.h")
            s.ok("step 3")
        finally:
            s.close()

        if not trace_path.exists() or trace_path.stat().st_size == 0:
            failures.append(("perf:spall", f"missing or empty trace at {trace_path}", []))
            return failures, checks

        budgets = [
            ("--budget", f"guest_step={150.0 * budget_scale:.2f}"),
            ("--budget-p95", f"guest_step={16.6 * budget_scale:.2f}"),
            ("--budget-avg", f"guest_step={12.0 * budget_scale:.2f}"),
            ("--budget-steady", f"tm_rebuild_layout={8.0 * budget_scale:.2f}"),
            ("--budget", f"tm_squarify={1.0 * budget_scale:.2f}"),
            ("--budget", f"tm_custom_draw={4.0 * budget_scale:.2f}"),
            ("--budget", f"tok_rebuild={5.0 * budget_scale:.2f}"),
            ("--budget", f"source_index={3.0 * budget_scale:.2f}"),
        ]
        cmd = [str(PROF_DUMP_BIN), str(trace_path), "--quiet"]
        for flag, spec in budgets:
            cmd.extend([flag, spec])
        proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        lines = [line.strip() for line in proc.stdout.splitlines() if line.strip()]
        if proc.returncode != 0:
            failed_lines = [l for l in lines if l.startswith("FAIL")]
            if not failed_lines:
                failed_lines = lines or [proc.stderr.strip()]
            failures.append(("perf:managerc", f"prof_dump exited {proc.returncode}", failed_lines))
        else:
            for line in lines:
                checks.append(line.replace("PASS budget ", "perf:"))

    return failures, checks


def gate_clang():
    failures = []
    checks = []
    for app_name in ("demo", "managerc"):
        s = HeadlessSession(f"apps/{app_name}", size="1280x800")
        try:
            deadline = time.monotonic() + 10.0
            reply = ""
            while time.monotonic() < deadline:
                s.ok("step 1")
                reply = s.ok("warnings")
                if "done=1" in reply:
                    break
                time.sleep(0.05)
            first = reply.splitlines()[0] if reply else ""
            fields = dict(re.findall(r"(\w+)=([^\s]+)", first))
            done = int(fields.get("done", "0"))
            errors = int(fields.get("errors", "1"))
            warnings = int(fields.get("warnings", "0"))
            label = f"clang:{app_name}"
            if not done:
                failures.append((label, "async clang check did not finish within 10s", []))
            elif errors > 0 or warnings > 0:
                diag = [l for l in reply.splitlines()[1:] if l.strip()][:12]
                failures.append((label, f"errors={errors} warnings={warnings}", diag))
            else:
                checks.append(f"{label} (errors=0, warnings={warnings})")
        finally:
            s.close()

    # Also verify all co-loaded ManagerC auxiliary plugins with clang -Wall -Wextra.
    plugins_root = ROOT / "apps/managerc/plugins"
    if plugins_root.is_dir():
        for pdir in sorted(plugins_root.iterdir()):
            app_c = pdir / "app.c"
            if not app_c.is_file():
                continue
            label = f"clang:plugin/{pdir.name}"
            proc = subprocess.run(
                [
                    "clang", "-fsyntax-only", "-Wall", "-Wextra",
                    f"-I{pdir}",
                    f"-I{ROOT / 'include'}",
                    f"-I{ROOT / 'third_party/unravel'}",
                    f"-I{ROOT / 'third_party/stb'}",
                    str(app_c),
                ],
                cwd=ROOT,
                capture_output=True,
                text=True,
            )
            diag_lines = [l for l in proc.stderr.splitlines() if l.strip()]
            if proc.returncode != 0 or any("warning:" in l or "error:" in l for l in diag_lines):
                failures.append((label, f"clang exited {proc.returncode} ({len(diag_lines)} diag lines)", diag_lines[:12]))
            else:
                checks.append(f"{label} (errors=0, warnings=0)")
    return failures, checks


def gate_contracts(repo_path, skip_redirects):
    failures = []
    checks = []
    repo = Path(repo_path).resolve()

    if not skip_redirects:
        proc = subprocess.run(
            [str(FASTC_BIN), "redirects", str(repo), "--check"],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            lines = [l for l in proc.stdout.splitlines() if l.strip()][:16]
            failures.append(("contracts:redirects", "unresolved ManagerC redirects or explain questions", lines))
        else:
            checks.append("contracts:redirects (0 pending)")

    contracts_file = repo / ".managerc_contracts"
    if contracts_file.exists():
        contract_count = 0
        bad_lines = []
        for lineno, raw in enumerate(contracts_file.read_text(errors="replace").splitlines(), 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            match = re.match(r"^lock\s+([0-9a-fA-F]{16})\s+(\w+)\s+([^:\s]+):(\d+)\s+\|\s+(.+?)\s+\|\s*(.*)$", line)
            if not match:
                bad_lines.append(f".managerc_contracts:{lineno}: malformed contract line: {line}")
                continue
            contract_count += 1
            rel_path = match.group(3)
            if rel_path != "." and not (repo / rel_path).exists():
                bad_lines.append(f".managerc_contracts:{lineno}: locked target missing: {rel_path} ({match.group(5)})")
        if bad_lines:
            failures.append(("contracts:file", f"{len(bad_lines)} invalid/stale entries in .managerc_contracts", bad_lines))
        else:
            checks.append(f"contracts:file ({contract_count} valid)")
    else:
        checks.append("contracts:file (none)")

    return failures, checks


def gate_style():
    failures = []
    checks = []
    proc = subprocess.run(
        ["python3", str(ROOT / "scripts/style_check.py")],
        cwd=ROOT, capture_output=True, text=True, timeout=30,
    )
    if proc.returncode != 0:
        details = [ln for ln in (proc.stderr or proc.stdout).splitlines() if ln.strip()]
        failures.append(("style:lint", "style check regression detected", details))
    else:
        checks.append(proc.stdout.strip() or "style:lint ok")
    return failures, checks


def main():
    parser = argparse.ArgumentParser(description="Run FastC programmatic headless verification gates.")
    parser.add_argument("--repo", default=str(ROOT), help="Repository path for redirects/contracts check")
    parser.add_argument("--only", default="", help="Comma-separated subset of gates: layout,stale,perf,clang,contracts")
    parser.add_argument("--budget-scale", type=float, default=1.0, help="Multiplier applied to Spall ms budgets")
    parser.add_argument("--skip-redirects", action="store_true", help="Skip failing on open ManagerC redirects")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 4), help="Parallel worker count (1 = serial)")
    args = parser.parse_args()

    if not FASTC_BIN.exists() or not PROF_DUMP_BIN.exists():
        print("ERR missing binaries: run `make fastc prof-dump` first", file=sys.stderr)
        return 2

    all_gates = ["layout", "stale", "perf", "clang", "contracts", "style"]
    selected = [g.strip() for g in args.only.split(",") if g.strip()] if args.only else all_gates
    for g in selected:
        if g not in all_gates:
            print(f"ERR unknown gate {g!r} (valid: {','.join(all_gates)})", file=sys.stderr)
            return 2

    t0 = time.monotonic()
    total_failures = []
    total_checks = []
    jobs = max(1, args.jobs)

    # Run non-perf gates in parallel; keep `perf` isolated so Spall budgets run on idle cores.
    parallel_gates = [g for g in selected if g != "perf"]
    layout_jobs = jobs if len(parallel_gates) == 1 else 1

    runners = {
        "layout": lambda: gate_layout(layout_jobs),
        "stale": gate_stale_frames,
        "perf": lambda: gate_perf(args.budget_scale),
        "clang": gate_clang,
        "contracts": lambda: gate_contracts(args.repo, args.skip_redirects),
        "style": gate_style,
    }

    def run_one(name):
        gt0 = time.monotonic()
        failures, checks = runners[name]()
        return name, failures, checks, (time.monotonic() - gt0) * 1000.0

    results = {}
    # Run `perf` first on idle cores so Spall latency budgets are completely free of
    # background clang or parallel-gate CPU contention.
    if "perf" in selected:
        _, failures, checks, dt_ms = run_one("perf")
        results["perf"] = (failures, checks, dt_ms)

    if jobs > 1 and len(parallel_gates) > 1:
        with ThreadPoolExecutor(max_workers=min(jobs, len(parallel_gates))) as pool:
            for name, failures, checks, dt_ms in pool.map(run_one, parallel_gates):
                results[name] = (failures, checks, dt_ms)
    else:
        for name in parallel_gates:
            _, failures, checks, dt_ms = run_one(name)
            results[name] = (failures, checks, dt_ms)

    for name in selected:
        failures, checks, dt_ms = results[name]
        total_checks.extend(checks)
        total_failures.extend(failures)
        status = "FAIL" if failures else "PASS"
        print(f"[{status}] {name:<10s} ({len(checks)} ok, {len(failures)} fail, {dt_ms:.0f} ms)")
        for item in checks:
            if name == "perf":
                print(f"  {item}")
        for label, summary, details in failures:
            print(f"  FAIL {label}: {summary}")
            for detail in details[:12]:
                print(f"    {detail}")

    elapsed = time.monotonic() - t0
    if total_failures:
        print(f"\nGATES FAILED: {len(total_failures)} failure(s), {len(total_checks)} passed in {elapsed:.2f}s")
        return 1
    print(f"\nGATES PASSED: {len(total_checks)} checks passed in {elapsed:.2f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
