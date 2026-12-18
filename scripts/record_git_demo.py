#!/usr/bin/env python3
"""Record a crisp WebM showcase of ManagerC's treemap Git animations and diff tooltip."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def git(repo: Path, *args: str) -> None:
    subprocess.run(
        ["git", "-C", str(repo), "-c", "user.name=FastC Demo", "-c", "user.email=demo@fastc.local", *args],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


def make_c_file(path: Path, func_prefix: str, blocks: int, body_extra: str = "") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [f"/* {path.name} — FastC demo module */", "#include <stdint.h>", ""]
    for i in range(blocks):
        lines.extend([
            f"int {func_prefix}_step_{i}(int count, int limit) {{",
            f"    int acc = {i + 1};",
            f"    for (int k = 0; k < count && k < limit; ++k) {{",
            f"        acc += (k * 3) ^ (limit - k);",
            f"    }}",
            f"    return acc;",
            f"}}",
            "",
        ])
    if body_extra:
        lines.append(body_extra)
    path.write_text("\n".join(lines) + "\n")


def build_demo_repo(repo: Path) -> None:
    repo.mkdir(parents=True, exist_ok=True)
    git(repo, "init", "-q")

    layout = [
        ("render/shader.c", "shader", 18),
        ("render/atlas.c", "atlas", 14),
        ("render/batch.c", "batch", 12),
        ("render/oklab.h", "oklab", 9),
        ("core/scheduler.c", "sched", 16),
        ("core/arena.c", "arena", 11),
        ("core/snapshot.c", "snap", 13),
        ("core/replay.c", "replay", 10),
        ("ui/layout.c", "layout", 15),
        ("ui/widgets.c", "widget", 13),
        ("ui/dropdown.c", "drop", 9),
        ("ui/scroll.c", "scroll", 8),
        ("platform/x11_window.c", "x11", 12),
        ("platform/audio.c", "audio", 8),
        ("platform/watch.c", "watch", 7),
        ("net/ipc_pipe.c", "ipc", 11),
        ("net/ctl_sock.c", "ctl", 9),
    ]
    for rel, prefix, blocks in layout:
        extra = ""
        if rel == "render/shader.c":
            extra = (
                "float compute_blend_factor(float dt, float rate) {\n"
                "    if (dt <= 0.0f) return 0.0f;\n"
                "    float alpha = dt * rate;\n"
                "    return alpha > 1.0f ? 1.0f : alpha;\n"
                "}\n"
            )
        elif rel == "core/scheduler.c":
            extra = (
                "int pick_worker_lanes(int jobs, int max_lanes) {\n"
                "    if (jobs < 16) return 1;\n"
                "    int lanes = jobs / 8;\n"
                "    return lanes > max_lanes ? max_lanes : lanes;\n"
                "}\n"
            )
        make_c_file(repo / rel, prefix, blocks, extra)

    git(repo, "add", ".")
    git(repo, "commit", "-q", "-m", "Initial demo repository")


def main() -> int:
    root_dir = Path(__file__).resolve().parent.parent
    out_path = Path(sys.argv[1]) if len(sys.argv) > 1 else (root_dir / "demos" / "treemap_git_demo.webm")
    out_path = out_path.resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fps = int(sys.argv[2]) if len(sys.argv) > 2 else 30

    with tempfile.TemporaryDirectory(prefix="fastc_git_demo_") as tmp:
        repo = Path(tmp) / "demo_repo"
        state_dir = Path(tmp) / "state"
        build_demo_repo(repo)

        env = dict(os.environ, XDG_STATE_HOME=str(state_dir))
        if not env.get("DISPLAY"):
            env["DISPLAY"] = ":0.0"

        proc = subprocess.Popen(
            [str(root_dir / "bin" / "fastc"), "--app", str(root_dir / "apps" / "managerc"),
             "--no-watch", "--stdio", "--fresh"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=env,
        )

        def cmd(line: str) -> str:
            assert proc.stdin and proc.stdout
            proc.stdin.write(line + "\n")
            proc.stdin.flush()
            out_lines = []
            while True:
                ln = proc.stdout.readline()
                if not ln:
                    break
                if ln.strip() == "END":
                    break
                out_lines.append(ln.rstrip("\n"))
            return "\n".join(out_lines)

        def smooth_move(x0: int, y0: int, x1: int, y1: int, duration: float, steps: int = 18) -> None:
            for i in range(1, steps + 1):
                t = i / steps
                # Smoothstep ease-in-out
                u = t * t * (3.0 - 2.0 * t)
                x = int(x0 + (x1 - x0) * u)
                y = int(y0 + (y1 - y0) * u)
                cmd(f"input move {x} {y}")
                time.sleep(duration / steps)

        def find_tile_center(filename: str) -> tuple[int, int]:
            txt = cmd("dump layout text")
            # Match file tile inside treemap area (x > 260, y > 70, y < 740).
            matches = re.findall(rf'TEXT (\d+) (\d+) font=\d+ "{re.escape(filename)}"', txt)
            for sx, sy in matches:
                x, y = int(sx), int(sy)
                if x > 260 and 75 < y < 730:
                    return (x + 28, y + 18)
            raise RuntimeError(f"Could not find treemap tile for {filename} in:\n{txt}")

        try:
            # Wait for window & initial project load.
            time.sleep(0.6)
            cmd(f"project open {repo}")
            cmd("project tree-sync")
            cmd("project git-sync")
            time.sleep(0.3)

            # Switch Color lens to Git diff.
            cmd("input click-widget color_mode")
            time.sleep(0.15)
            cmd("input click-widget color_mode:Git diff")
            time.sleep(0.35)

            # Move cursor to a clean neutral starting spot.
            cur_x, cur_y = 330, 120
            cmd(f"input move {cur_x} {cur_y}")
            time.sleep(0.25)

            shader_pos = find_tile_center("shader.c")
            sched_pos = find_tile_center("scheduler.c")

            # Start recording WebM!
            rec_start = cmd(f"record start {out_path} {fps}")
            print(rec_start)
            assert rec_start.startswith("OK record_started"), rec_start

            # 1. Clean baseline (~1.2s)
            time.sleep(1.2)

            # 2. Small edit #1: render/shader.c (4-line diff -> triggers edit flare & small diff tooltip)
            shader_file = repo / "render" / "shader.c"
            shader_text = shader_file.read_text()
            shader_text = shader_text.replace(
                "    float alpha = dt * rate;\n"
                "    return alpha > 1.0f ? 1.0f : alpha;",
                "    float k = dt * rate;\n"
                "    float alpha = k / (1.0f + k * 0.5f);\n"
                "    return alpha > 1.0f ? 1.0f : alpha;",
            )
            shader_file.write_text(shader_text)
            cmd("project git-refresh")
            time.sleep(0.95)

            # 3. Small edit #2: core/scheduler.c + new small untracked file ui/tooltip.c
            sched_file = repo / "core" / "scheduler.c"
            sched_text = sched_file.read_text()
            sched_text = sched_text.replace(
                "    if (jobs < 16) return 1;\n"
                "    int lanes = jobs / 8;",
                "    if (jobs < 32) return 1;\n"
                "    int lanes = (jobs + 7) / 8;",
            )
            sched_file.write_text(sched_text)
            (repo / "ui" / "tooltip.c").write_text(
                "/* Highlighted diff hover tooltip */\n"
                "int tooltip_should_show(float dwell_sec, int diff_lines) {\n"
                "    return dwell_sec >= 0.35f && diff_lines > 0 && diff_lines <= 24;\n"
                "}\n"
            )
            cmd(f"project open {repo}")
            cmd("project tree-sync")
            cmd("project git-sync")
            cmd("project decision-scope 0")
            cmd("project decision-sync")
            time.sleep(0.6)

            # Re-locate tiles after adding tooltip.c
            shader_pos = find_tile_center("shader.c")
            sched_pos = find_tile_center("scheduler.c")

            # 4. ~5.2 seconds with uncommitted files: hover shader.c -> diff tooltip, then scheduler.c -> diff tooltip
            smooth_move(cur_x, cur_y, shader_pos[0], shader_pos[1], 0.45)
            cur_x, cur_y = shader_pos
            time.sleep(2.5)

            smooth_move(cur_x, cur_y, sched_pos[0], sched_pos[1], 0.45)
            cur_x, cur_y = sched_pos
            time.sleep(2.1)

            # Move cursor gently off to a quiet area so undo & commit animations are completely unobstructed
            smooth_move(cur_x, cur_y, 320, 748, 0.35)
            time.sleep(0.35)

            # 5. Undo / discard edit on core/scheduler.c -> quiet direct fade to neutral gray!
            git(repo, "checkout", "--", "core/scheduler.c")
            cmd("project git-refresh")
            time.sleep(1.55)

            # 6. Commit render/shader.c + ui/tooltip.c -> pearl-white -> soft sage -> archival gray commit seal!
            git(repo, "add", "render/shader.c", "ui/tooltip.c")
            git(repo, "commit", "-q", "-m", "Refine blend factor and add tooltip guard")
            cmd("project git-refresh")
            time.sleep(1.9)

            # Stop recording and finalize WebM cleanly.
            rec_stop = cmd("record stop")
            print(rec_stop)
            assert rec_stop.startswith("OK record_stopped"), rec_stop
            cmd("host_stop")
        finally:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=3)

    if not out_path.exists() or out_path.stat().st_size < 4096:
        print(f"ERROR: WebM output missing or too small: {out_path}", file=sys.stderr)
        return 1
    print(f"Recorded {out_path} ({out_path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
