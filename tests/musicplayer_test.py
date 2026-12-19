#!/usr/bin/env python3
"""End-to-end headless tests for FastC's Zero-Latency Music Player (apps/musicplayer)."""
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FASTC_BIN = ROOT / "bin" / "fastc"


def write_wav(path: Path, dur_sec: float, freq: float, rate: int = 48000):
    n = int(dur_sec * rate)
    samples = bytearray()
    for i in range(n):
        v = int(9000 * math.sin(2.0 * math.pi * freq * i / rate))
        samples += struct.pack("<hh", v, v)
    data_sz = len(samples)
    hdr = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF", 36 + data_sz, b"WAVE",
        b"fmt ", 16, 1, 2, rate, rate * 4, 4, 16,
        b"data", data_sz,
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(hdr)
        f.write(samples)


def write_wav_padded(path: Path, lead_sil: float, tone_dur: float, trail_sil: float,
                     freq: float, rate: int = 48000):
    n_lead = int(lead_sil * rate)
    n_tone = int(tone_dur * rate)
    n_trail = int(trail_sil * rate)
    samples = bytearray(b"\x00\x00\x00\x00" * n_lead)
    for i in range(n_tone):
        v = int(9000 * math.sin(2.0 * math.pi * freq * i / rate))
        samples += struct.pack("<hh", v, v)
    samples += b"\x00\x00\x00\x00" * n_trail
    data_sz = len(samples)
    hdr = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF", 36 + data_sz, b"WAVE",
        b"fmt ", 16, 1, 2, rate, rate * 4, 4, 16,
        b"data", data_sz,
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(hdr)
        f.write(samples)


def write_pcm(path: Path, dur_sec: float, freq: float, rate: int = 48000):
    n = int(dur_sec * rate)
    samples = bytearray()
    for i in range(n):
        v = int(9000 * math.sin(2.0 * math.pi * freq * i / rate))
        samples += struct.pack("<hh", v, v)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(samples)


class FastCSession:
    def __init__(self, env):
        self.proc = subprocess.Popen(
            [str(FASTC_BIN), "--app", "apps/musicplayer", "--headless", "--no-watch", "--stdio"],
            cwd=ROOT,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=env,
        )

    def cmd(self, line: str) -> str:
        assert self.proc.stdin and self.proc.stdout
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()
        out = []
        while True:
            ln = self.proc.stdout.readline()
            if not ln:
                raise RuntimeError(f"fastc exited early during '{line}'")
            ln = ln.rstrip("\r\n")
            if ln == "END":
                break
            out.append(ln)
        return "\n".join(out)

    def step(self, n: int = 1, dt_ms: float = 16.67) -> str:
        rep = self.cmd(f"step {n} {dt_ms}")
        assert rep.startswith("OK "), f"step failed: {rep}"
        return rep

    def widgets(self) -> dict:
        rep = self.cmd("dump layout widgets")
        res = {}
        pat = re.compile(
            r'^WIDGET "([^"]*)" x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) cx=(-?\d+) cy=(-?\d+) label="([^"]*)"(.*)$'
        )
        for ln in rep.splitlines():
            m = pat.match(ln)
            if m:
                res[m.group(1)] = {
                    "x": int(m.group(2)),
                    "y": int(m.group(3)),
                    "w": int(m.group(4)),
                    "h": int(m.group(5)),
                    "cx": int(m.group(6)),
                    "cy": int(m.group(7)),
                    "label": m.group(8),
                    "disabled": "disabled=1" in m.group(9),
                }
        return res

    def texts_pos(self) -> list:
        rep = self.cmd("dump layout text")
        out = []
        pat = re.compile(r'^TEXT (-?\d+) (-?\d+) font=\d+ "(.*)"$')
        for ln in rep.splitlines():
            m = pat.match(ln)
            if m:
                out.append((int(m.group(1)), int(m.group(2)), m.group(3)))
        return out

    def texts(self) -> list:
        return [t for _, _, t in self.texts_pos()]

    def state(self) -> dict:
        rep = self.cmd("dump state")
        res = {}
        for ln in rep.splitlines():
            if "=" in ln and not ln.startswith("OK "):
                k, v = ln.split("=", 1)
                res[k.strip()] = v.strip()
        return res

    def wait_scan(self, expected_count: int):
        for _ in range(40):
            self.step(2)
            txts = self.texts()
            if any(f"Music ({expected_count} " in t for t in txts):
                return
            time.sleep(0.03)
        raise AssertionError(f"scan did not find {expected_count} tracks; texts={self.texts()[:12]}")

    def ctrl_key(self, key: str):
        self.cmd("input keydown ctrl")
        self.cmd(f"input key {key}")
        self.step(1)
        self.cmd("input keyup ctrl")
        self.step(2)

    def shift_click(self, x: int, y: int):
        self.cmd("input keydown shift")
        self.cmd(f"input click {x} {y}")
        self.step(1)
        self.cmd("input keyup shift")
        self.step(2)

    def close(self):
        try:
            self.cmd("host_stop")
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()


def run_tests():
    with tempfile.TemporaryDirectory(prefix="fastc_mp_test_") as td:
        root_tmp = Path(td)
        mdir = root_tmp / "music"
        sdir = root_tmp / "state"
        mdir.mkdir()
        sdir.mkdir()

        # Create 4 distinct audio files (WAV + PCM, CJK + Cyrillic + nested subdir)
        f_cjk = mdir / "日本語曲.wav"
        f_cyr = mdir / "Кириллица_трек.wav"
        f_eng = mdir / "alpha_track.wav"
        f_pcm = mdir / "sub" / "raw_clip.pcm"

        write_wav(f_eng, 3.0, 261.6)
        write_wav(f_cyr, 5.0, 329.6)
        write_wav(f_cjk, 4.0, 440.0)
        write_pcm(f_pcm, 2.0, 523.2)

        # Distinct mtimes so Modified/Added sort order is deterministic
        base_t = 1700000000
        os.utime(f_eng, (base_t + 100, base_t + 100))
        os.utime(f_pcm, (base_t + 200, base_t + 200))
        os.utime(f_cyr, (base_t + 300, base_t + 300))
        os.utime(f_cjk, (base_t + 400, base_t + 400))

        env = os.environ.copy()
        env["MUSICPLAYER_DIR"] = str(mdir)
        env["XDG_STATE_HOME"] = str(sdir)
        env["FASTC_NO_CLANG"] = "1"

        s = FastCSession(env)
        try:
            # 1. Initial scan, CJK + Cyrillic + PCM support, zero layout audit issues, Tufte cleanliness
            s.wait_scan(4)
            audit = s.cmd("audit layout")
            assert "issues=0" in audit, f"layout audit failed: {audit}"
            txts0 = s.texts()
            assert not any("No track playing" in t for t in txts0), f"scrubber must not show 'No track playing': {txts0}"
            assert not any("Shift+Drag" in t for t in txts0), f"playlist must not show control hint: {txts0}"
            assert not any(t in ("0.85", "85%", " 85%", "Vol", "Load", "#") for t in txts0), f"unwanted text chrome: {txts0}"
            assert any("00:00 / 00:00" in t for t in txts0), f"time readout must always be shown when idle: {txts0}"
            w = s.widgets()
            # Subtle outer padding (ROOT_PAD=5) & no top bar/reload button; Folder & Palette in bottom transport bar
            assert "mp_rescan" not in w, f"reload button must be removed: {w.keys()}"
            assert 5 <= w["mp_filter"]["y"] <= 14, f"inline filter should sit in top Music header with subtle padding: {w['mp_filter']}"
            assert w["mp_open_folder"]["y"] > 740 and w["mp_cmd_btn"]["y"] > 740, (
                f"Folder & Palette buttons should sit in bottom transport bar: {w['mp_open_folder']} {w['mp_cmd_btn']}"
            )
            # Transfer gutter must sit to the right of Date column, next to split with >=10px buffer
            assert w["lg_0"]["x"] > w["mp_sort_date"]["x"], f"transfer gutter should be next to split: {w['lg_0']} vs {w['mp_sort_date']}"
            labels = [w[f"ln_{i}"]["label"] for i in range(4)]
            assert "日本語曲.wav" in labels, f"CJK filename missing: {labels}"
            assert "Кириллица_трек.wav" in labels, f"Cyrillic filename missing: {labels}"
            assert "raw_clip.pcm" in labels, f"PCM file missing: {labels}"
            assert "alpha_track.wav" in labels, f"English WAV missing: {labels}"
            print("[1/13] CJK/Cyrillic/WAV/PCM scan, idle time/knob, subtle pad & audit=0: PASS")

            # 2. Column sorting (Name, Length, Right-click Date toggle) + column resize + undo
            s.cmd("input click-widget mp_sort_name")
            s.step(2)
            w = s.widgets()
            assert w["ln_0"]["label"] == "alpha_track.wav", f"expected alpha_track.wav first by name asc, got {w['ln_0']}"

            s.cmd("input click-widget mp_sort_len")
            s.step(2)
            w = s.widgets()
            assert w["ln_0"]["label"] == "Кириллица_трек.wav", f"expected 5s track first by length desc, got {w['ln_0']}"

            # Right-click Date header to switch Added -> Modified (newest first: 日本語曲.wav)
            dt_w = w["mp_sort_date"]
            s.cmd(f"input rclick {dt_w['cx']} {dt_w['cy']}")
            s.step(2)
            w = s.widgets()
            assert "Modified" in w["mp_sort_date"]["label"], f"right-click did not switch to Modified: {w['mp_sort_date']}"
            assert w["ln_0"]["label"] == "日本語曲.wav", f"expected newest modified first, got {w['ln_0']}"

            # Drag column divider between Name and Length + Ctrl+Z undo
            col_before = float(s.state()["col_len_w"])
            div_x = w["mp_sort_len"]["x"] - 3
            div_y = w["mp_sort_len"]["cy"]
            s.cmd(f"input mousedown {div_x} {div_y}")
            s.step(1)
            s.cmd(f"input move {div_x - 30} {div_y}")
            s.step(1)
            s.cmd(f"input mouseup {div_x - 30} {div_y}")
            s.step(2)
            col_after = float(s.state()["col_len_w"])
            assert col_after > col_before + 20.0, f"Name|Length column drag failed: {col_before} -> {col_after}"
            s.ctrl_key("z")
            col_undone = float(s.state()["col_len_w"])
            assert abs(col_undone - col_before) < 1.0, f"column resize undo failed: {col_undone} vs {col_before}"

            # Drag Length|Date divider right by +20px: Name stays fixed while Length grows and Date shrinks 1:1
            w = s.widgets()
            name_w_before = w["mp_sort_name"]["w"]
            len_before = float(s.state()["col_len_w"])
            date_before = float(s.state()["col_date_w"])
            dd_x = w["mp_sort_date"]["x"] - 3
            dd_y = w["mp_sort_date"]["cy"]
            s.cmd(f"input mousedown {dd_x} {dd_y}")
            s.step(1)
            s.cmd(f"input move {dd_x + 20} {dd_y}")
            s.step(1)
            s.cmd(f"input mouseup {dd_x + 20} {dd_y}")
            s.step(2)
            w_after_dd = s.widgets()
            assert abs(w_after_dd["mp_sort_name"]["w"] - name_w_before) <= 1, (
                f"Length|Date drag must not shift Name column: {name_w_before} -> {w_after_dd['mp_sort_name']['w']}"
            )
            assert float(s.state()["col_date_w"]) < date_before - 15.0, "Date column should shrink"
            assert float(s.state()["col_len_w"]) > len_before + 15.0, "Length column should grow 1:1"
            s.ctrl_key("z")
            assert abs(float(s.state()["col_date_w"]) - date_before) < 1.0, "Length|Date drag undo failed"
            print("[2/12] Column sorting, Modified toggle, 1:1 column resize & undo: PASS")

            # 3. Single-click plays immediately from library (zero row-selection state!) -> title updates & row lit up
            w = s.widgets()
            st0 = s.state()
            assert "lib_selected" not in st0 and "pl_selected" not in st0, f"selection state should be removed: {st0.keys()}"
            r0 = w["ln_0"]  # 日本語曲.wav (4.0s)
            s.cmd(f"input click {r0['cx']} {r0['cy']}")
            s.step(3)
            txts = s.texts()
            assert any("LIBRARY" in t for t in txts), f"missing LIBRARY source badge: {txts}"
            assert any("\u25b8" in t and "日本語曲.wav" in t for t in txts), f"playing song not lit up in lister: {txts}"
            st = s.state()
            assert "Music Player" in st["title_buf"] and "日本語曲.wav" in st["title_buf"], f"bad title: {st['title_buf']}"
            print("[3/14] Single-click library play, active row highlight & dynamic window title: PASS")

            # 4. Painting semantics via '+' gutter drag across rows 0..2 + atomic Ctrl+Z / Ctrl+Y
            w = s.widgets()
            g0, g1, g2 = w["lg_0"], w["lg_1"], w["lg_2"]
            s.cmd(f"input mousedown {g0['cx']} {g0['cy']}")
            s.step(1)
            s.cmd(f"input move {g1['cx']} {g1['cy']}")
            s.step(1)
            s.cmd(f"input move {g2['cx']} {g2['cy']}")
            s.step(1)
            s.cmd(f"input mouseup {g2['cx']} {g2['cy']}")
            s.step(2)
            txts = s.texts()
            # 4s (cjk) + 5s (cyr) + 2s (pcm) = 11s -> "Playlist (3 · 00:11)"
            assert any("Playlist (3 " in t and "00:11" in t for t in txts), f"paint playlist runtime wrong: {txts}"

            # Undo entire paint stroke in ONE Ctrl+Z, then Redo in ONE Ctrl+Y
            s.ctrl_key("z")
            txts = s.texts()
            assert any("Playlist (0 " in t for t in txts), f"Ctrl+Z did not undo paint stroke atomically: {txts}"
            s.ctrl_key("y")
            txts = s.texts()
            assert any("Playlist (3 " in t and "00:11" in t for t in txts), f"Ctrl+Y did not redo paint stroke: {txts}"

            # Test mirrored Playlist × remove gutter: sits left of track name (next to split) & supports paint-remove drag!
            w = s.widgets()
            assert w["px_0"]["x"] < w["pn_0"]["x"], f"playlist × gutter must mirror Music side next to split: {w['px_0']} vs {w['pn_0']}"
            x0, x1 = w["px_0"], w["px_1"]
            s.cmd(f"input mousedown {x0['cx']} {x0['cy']}")
            s.step(1)
            s.cmd(f"input move {x1['cx']} {x1['cy']}")
            s.step(1)
            s.cmd(f"input mouseup {x1['cx']} {x1['cy']}")
            s.step(2)
            assert any("Playlist (1 " in t for t in s.texts()), f"paint-remove drag should remove 2 rows atomically: {s.texts()}"
            s.ctrl_key("z")
            assert any("Playlist (3 " in t and "00:11" in t for t in s.texts()), "Ctrl+Z did not restore paint-removed rows"

            # Test Shift+Click transfer: adds in Library and removes in Playlist (both undoable via Ctrl+Z)
            w = s.widgets()
            r3 = w["ln_3"]  # alpha_track.wav (3s, not yet in playlist)
            s.shift_click(r3["cx"], r3["cy"])
            assert any("Playlist (4 " in t and "00:14" in t for t in s.texts()), f"Shift+Click library add failed: {s.texts()}"
            w = s.widgets()
            p3 = w["pn_3"]
            s.shift_click(p3["cx"], p3["cy"])
            assert any("Playlist (3 " in t and "00:11" in t for t in s.texts()), f"Shift+Click playlist remove failed: {s.texts()}"
            s.ctrl_key("z")
            assert any("Playlist (4 " in t and "00:14" in t for t in s.texts()), "Ctrl+Z did not undo Shift+Click playlist remove"
            s.ctrl_key("z")
            assert any("Playlist (3 " in t and "00:11" in t for t in s.texts()), "Ctrl+Z did not undo Shift+Click library add"

            # Test Clear + Ctrl+Z restore
            s.cmd("input click-widget mp_pl_clr")
            s.step(2)
            assert any("Playlist (0 " in t for t in s.texts()), "Clear did not empty playlist"
            s.ctrl_key("z")
            assert any("Playlist (3 " in t for t in s.texts()), "Ctrl+Z did not restore cleared playlist"
            print("[4/14] Mirrored paint gutters, Shift+Click transfer, Clear & unified Ctrl+Z/Y: PASS")

            # 5. Single-click playlist item -> switches to PLAYLIST badge & shifts split ratio
            w = s.widgets()
            p0 = w["pn_0"]
            s.cmd(f"input click {p0['cx']} {p0['cy']}")
            s.step(3)
            txts = s.texts()
            assert any("PLAYLIST" in t for t in txts), f"missing PLAYLIST indicator: {txts}"
            split_pl = float(s.state()["split_ratio"])
            assert split_pl < 0.50, f"expected split_ratio to shift toward playlist (<0.50), got {split_pl}"
            print("[5/14] Playlist single-click playback indicator & split shift: PASS")

            # 6. Two-lane Scrubber (upper seek rail vs lower offset white crop pins) + wave popover + wheel + Clear Crop + Undo
            # Pause playback so position stays deterministic at seek target
            s.cmd("input click-widget mp_play")
            s.step(2)
            w = s.widgets()
            assert "mp_crop_in" not in w and "mp_crop_out" not in w, f"crop In/Out buttons should be dropped: {list(w.keys())}"
            # Scrubber spans x=view_x+3 .. (time_lbl.x - 4) with 10px internal rail padding
            time_tx = next(x for x, _, t in s.texts_pos() if " / " in t)
            s_x = 5 + 3
            s_w = (time_tx - 12) - s_x
            bar_x = s_x + 10
            bar_w = s_w - 20
            # mp_crop_clr sits vertically centered inside scrub_bar (height = scrub_bar_h - 6)
            scrub_y_top = w["mp_crop_clr"]["y"] - 5
            rail_y = scrub_y_top + 8
            pin_y = scrub_y_top + 23
            # Drag lower-lane white start & end crop pins cleanly without seeking conflict!
            s.cmd(f"input mousedown {int(bar_x)} {pin_y}")
            s.step(1)
            s.cmd(f"input move {int(bar_x + bar_w * 0.25)} {pin_y}")
            s.step(1)
            s.cmd(f"input mouseup {int(bar_x + bar_w * 0.25)} {pin_y}")
            s.step(2)
            s.cmd(f"input mousedown {int(bar_x + bar_w)} {pin_y}")
            s.step(1)
            s.cmd(f"input move {int(bar_x + bar_w * 0.75)} {pin_y}")
            s.step(1)
            s.cmd(f"input mouseup {int(bar_x + bar_w * 0.75)} {pin_y}")
            s.step(2)
            w = s.widgets()
            assert not w["mp_crop_clr"]["disabled"], "Clear Crop button should be enabled after offset pin drag"
            # No "[trim]" prefix in filenames!
            assert "[trim]" not in w["pn_0"]["label"], f"filename must not contain '[trim]': {w['pn_0']}"
            # Playlist total should drop from 11s to ~9s!
            txts = s.texts()
            assert any("Playlist (3 " in t and "00:09" in t for t in txts), f"playlist total should reflect pin crop (00:09): {txts}"

            # Clicking upper seek rail directly above start pin (bar_x + 50%) seeks cleanly without moving crop pin!
            s.cmd(f"input click {int(bar_x + bar_w * 0.50)} {rail_y}")
            s.step(2)
            assert any("00:01 / 00:02" in t for t in s.texts()), f"upper rail seek failed: {s.texts()}"

            # Hover start crop pin -> Tufte audio strength graph popover appears above scrubber with 0 layout issues
            s.cmd(f"input move {int(bar_x + bar_w * 0.25)} {pin_y}")
            s.step(3)
            wave_txts = s.texts()
            assert any(t.startswith("In ") and "Out " in t for t in wave_txts), f"audio strength graph popover did not appear on crop pin hover: {wave_txts}"
            assert "issues=0" in s.cmd("audit layout"), f"wave popover overlap detected: {s.cmd('audit layout')}"

            # Drag upper seek rail -> audio cuts while holding/scrubbing & wave popover appears
            s.cmd(f"input mousedown {int(bar_x + bar_w * 0.50)} {rail_y}")
            s.step(3)
            st_scrub = s.state()
            assert st_scrub["drag_mode"] == "5", f"expected DRAG_SCRUB during hold: {st_scrub}"
            assert any("(" in t and "\u2013" in t for t in s.texts()), f"wave popover did not appear during scrubber drag: {s.texts()}"
            assert "issues=0" in s.cmd("audit layout"), "wave popover audit failed during scrub drag"
            s.cmd(f"input mouseup {int(bar_x + bar_w * 0.50)} {rail_y}")
            s.step(3)
            assert s.state()["drag_mode"] == "0" and s.state()["scrub_was_playing"] == "0"

            # Mouse wheel over upper seek rail seeks cleanly within cropped bounds
            s.cmd(f"input move {int(bar_x + bar_w * 0.50)} {rail_y}")
            s.step(1)
            s.cmd("input scroll 0 -1")
            s.step(2)
            assert any("00:00 / 00:02" in t for t in s.texts()), f"scrubber wheel seek failed: {s.texts()}"

            # Mouse wheel over volume slider adjusts volume + supports Ctrl+Z undo
            vol_w = s.widgets()["mp_vol"]
            vol_before = float(s.state()["volume"])
            s.cmd(f"input move {vol_w['cx']} {vol_w['cy']}")
            s.step(1)
            s.cmd("input scroll 0 -2")
            s.step(2)
            vol_after = float(s.state()["volume"])
            assert vol_after < vol_before - 0.05, f"volume slider mouse wheel failed: {vol_before} -> {vol_after}"
            s.ctrl_key("z")
            assert abs(float(s.state()["volume"]) - vol_before) < 0.01, "volume wheel undo failed"

            # Clear Crop + Ctrl+Z restores crop (keeping crop persisted for restart/rename test!)
            s.cmd("input click-widget mp_crop_clr")
            s.step(2)
            w = s.widgets()
            assert w["mp_crop_clr"]["disabled"], "Clear Crop should disable after clearing"
            assert any("Playlist (3 " in t and "00:11" in t for t in s.texts()), "Clear Crop should restore 00:11 total"
            s.ctrl_key("z")
            w = s.widgets()
            assert not w["mp_crop_clr"]["disabled"], "Ctrl+Z should restore cleared crop"
            assert any("Playlist (3 " in t and "00:09" in t for t in s.texts()), "Ctrl+Z should restore 00:09 cropped total"
            print("[6/13] Non-destructive crop, wave popover, scrubber/slider wheel, Clear Crop & Undo: PASS")

            # 7. Loop & No-Repeat Shuffle (in both Playlist AND main Music lister without reordering!)
            w_before = [s.widgets()[f"pn_{i}"]["label"].lstrip("\u25b8 ") for i in range(3)]
            s.cmd("input click-widget mp_loop")      # Loop: All
            s.cmd("input click-widget mp_shuffle")   # Shuffle ON
            s.step(2)
            # Record shuffled forward sequence via media_next, then verify media_prev walks back identically
            def _song_title(tb: str) -> str:
                return tb.replace("[Paused] ", "")

            pl_seq = [_song_title(s.state()["title_buf"])]
            for _ in range(2):
                s.cmd("input key media_next")
                s.step(2)
                pl_seq.append(_song_title(s.state()["title_buf"]))
            assert len(set(pl_seq)) == 3, f"no-repeat shuffle repeated a track within 1 cycle: {pl_seq}"
            s.cmd("input key media_play")  # Pause so playhead stays at 0s
            s.step(2)
            assert "[Paused]" in s.state()["title_buf"], f"media_play did not pause: {s.state()['title_buf']}"
            s.cmd("input key media_prev")
            s.step(2)
            assert _song_title(s.state()["title_buf"]) == pl_seq[1], (
                f"media_prev did not obey shuffle order (step 1): got {s.state()['title_buf']} vs {pl_seq}"
            )
            s.cmd("input key media_prev")
            s.step(2)
            assert _song_title(s.state()["title_buf"]) == pl_seq[0], (
                f"media_prev did not obey shuffle order (step 2): got {s.state()['title_buf']} vs {pl_seq}"
            )
            w_after = [s.widgets()[f"pn_{i}"]["label"].lstrip("\u25b8 ") for i in range(3)]
            assert w_after == w_before, f"shuffle must NOT reorder visible playlist: {w_before} vs {w_after}"

            # Main Music lister: single-click ln_0 -> Shuffle visits all 4 tracks without repeat or reorder,
            # and media_prev walks backward through the exact shuffled history
            lib_before = [s.widgets()[f"ln_{i}"]["label"].lstrip("\u25b8 ") for i in range(4)]
            r0 = s.widgets()["ln_0"]
            s.cmd(f"input click {r0['cx']} {r0['cy']}")
            s.step(2)
            lib_seq = [_song_title(s.state()["title_buf"])]
            for _ in range(3):
                s.cmd("input key media_next")
                s.step(2)
                lib_seq.append(_song_title(s.state()["title_buf"]))
            assert len(set(lib_seq)) == 4, f"library shuffle failed to visit all 4 tracks without repeat: {lib_seq}"
            for expected in reversed(lib_seq[:-1]):
                s.cmd("input key media_prev")
                s.step(2)
                assert _song_title(s.state()["title_buf"]) == expected, (
                    f"library media_prev did not obey shuffle order: got {s.state()['title_buf']} expected {expected} (seq={lib_seq})"
                )
            lib_after = [s.widgets()[f"ln_{i}"]["label"].lstrip("\u25b8 ") for i in range(4)]
            assert lib_after == lib_before, f"library shuffle must NOT reorder visible lister: {lib_before} vs {lib_after}"
            print("[7/14] Loop, media keys & no-repeat Shuffle Next/Prev in Playlist & Library: PASS")

            # 8. Textbox focus blocks bare-key hotkeys (typing 's'/'m'/'l' into Filter)
            shuf_before = s.state()["shuffle"]
            mute_before = s.state()["muted"]
            s.cmd("input click-widget mp_filter")
            s.step(1)
            s.cmd("input key s")
            s.cmd("input text alpha")
            s.step(2)
            assert s.state()["shuffle"] == shuf_before, "typing in filter textbox must not toggle shuffle!"
            assert s.state()["muted"] == mute_before, "typing in filter textbox must not toggle mute!"
            assert any("Music (1 / 4" in t for t in s.texts()), f"filter 'alpha' did not filter to 1/4: {s.texts()[:10]}"
            s.cmd("input click-widget mp_flt_clr")
            s.step(2)
            print("[8/12] Filter textbox focus hotkey safety & live UTF-8 filtering: PASS")

            # 9. Command Palette -> click backdrop closes modal; Enter -> Folder Picker modal -> click backdrop closes
            s.cmd("input click-widget mp_cmd_btn")
            s.step(2)
            assert s.state()["modal"] == "2", f"clicking mp_cmd_btn should open palette: {s.state()['modal']}"
            # Clicking outside palette frame closes it cleanly like Esc
            s.cmd("input click 10 10")
            s.step(2)
            assert s.state()["modal"] == "0", f"clicking outside Command Palette did not close it: {s.state()['modal']}"

            # Open Folder Picker via button, verify click outside closes it cleanly
            s.cmd("input click-widget mp_open_folder")
            s.step(2)
            assert s.state()["modal"] == "1", f"clicking mp_open_folder should open folder modal: {s.state()['modal']}"
            s.cmd("input click 10 10")
            s.step(2)
            assert s.state()["modal"] == "0", f"clicking outside Folder Picker did not close it: {s.state()['modal']}"

            # Open Command Palette via Ctrl+P -> Enter -> descend into subfolder 'sub' -> switch back
            s.ctrl_key("p")
            pal_aud = s.cmd("audit layout")
            assert "issues=0" in pal_aud, f"palette audit failed: {pal_aud}"
            assert any("Open Music Folder" in t for t in s.texts()), f"palette missing Open Music Folder: {s.texts()}"
            # First command is "Open Music Folder..." — press Enter to open Folder Picker modal
            s.cmd("input key enter")
            s.step(2)
            assert "issues=0" in s.cmd("audit layout"), "folder modal audit failed"
            assert any("Open Music Folder" in t for t in s.texts()), "folder modal did not open from palette"
            w_f = s.widgets()
            assert "mp_bdir_0" in w_f and w_f["mp_bdir_0"]["label"] == "sub", f"expected 'sub' folder in picker: {w_f}"
            s.cmd("input click-widget mp_bdir_0")
            s.step(2)
            s.cmd("input click-widget mp_mf_open")
            s.wait_scan(1)  # Only raw_clip.pcm inside sub/
            # Switch back to parent mdir via Folder button + '..' + Open
            s.cmd("input click-widget mp_open_folder")
            s.step(2)
            s.cmd("input click-widget mp_mf_up")
            s.step(2)
            s.cmd("input click-widget mp_mf_open")
            s.wait_scan(4)
            # Filepath selection + paste replacement (including quoted path normalization) + folder drag-and-drop
            s.cmd("input click-widget mp_open_folder")
            s.step(2)
            assert s.state()["modal"] == "1", "expected folder picker open"
            s.ctrl_key("a")
            s.cmd(f'input text "{mdir / "sub"}"')
            s.step(3)
            s.cmd("input key enter")
            s.wait_scan(1)
            assert s.state()["modal"] == "0", "Enter on valid pasted quoted folder path should open & close modal"
            # Dropping a folder onto the window switches music_dir directly (and dismisses open folder modal)
            s.cmd("input click-widget mp_open_folder")
            s.step(2)
            assert s.state()["modal"] == "1"
            drop_r = s.cmd(f"input drop {mdir}")
            assert "handled=1" in drop_r, f"expected folder drop handled=1: {drop_r}"
            s.wait_scan(4)
            assert s.state()["modal"] == "0", "dropping a folder onto the window should dismiss folder modal"
            print("[9/14] Command Palette, Folder Picker selection/paste & folder drag-drop: PASS")

            # 9b. Live-preview Font Size dropdown (stable 14px self-size, hover preview, Esc revert, click commit, audit=0)
            s.cmd("input click-widget mp_font_dd")
            s.step(2)
            w_dd = s.widgets()
            assert "mp_font_dd:22 px" in w_dd, f"font dropdown menu did not open: {list(w_dd.keys())}"
            dd_h_before = w_dd["mp_font_dd:22 px"]["h"]
            opt22 = w_dd["mp_font_dd:22 px"]
            s.cmd(f"input move {opt22['cx']} {opt22['cy']}")
            s.step(3)
            st_prev = s.state()
            assert st_prev["font_preview_idx"] == "8" and st_prev["font_idx"] == "3", (
                f"expected live hover preview=8 committed=3, got {st_prev['font_preview_idx']} / {st_prev['font_idx']}"
            )
            w_dd_after = s.widgets()
            assert w_dd_after["mp_font_dd:22 px"]["h"] == dd_h_before, (
                f"font dropdown menu must keep steady height during 22px preview: {dd_h_before} -> {w_dd_after['mp_font_dd:22 px']['h']}"
            )
            assert "issues=0" in s.cmd("audit layout"), f"22px live preview failed layout audit: {s.cmd('audit layout')}"
            # Esc cancels live preview cleanly
            s.cmd("input key esc")
            s.step(2)
            st_esc = s.state()
            assert st_esc["font_preview_idx"] == "3" and st_esc["font_idx"] == "3", (
                f"Esc did not revert font preview: {st_esc['font_preview_idx']} / {st_esc['font_idx']}"
            )
            # Re-open and commit 18 px (index 6) -> persists across restart!
            s.cmd("input click-widget mp_font_dd")
            s.step(2)
            s.cmd("input click-widget mp_font_dd:18 px")
            s.step(3)
            assert s.state()["font_idx"] == "6", f"expected font_idx=6 after clicking 18 px: {s.state()['font_idx']}"
            assert "issues=0" in s.cmd("audit layout"), f"18px committed font failed layout audit: {s.cmd('audit layout')}"
            # Undo & Redo font size via Ctrl+Z / Ctrl+Y (leaving 18 px committed for persistence test)
            s.ctrl_key("z")
            assert s.state()["font_idx"] == "3", f"Ctrl+Z did not undo font size: {s.state()['font_idx']}"
            s.ctrl_key("y")
            assert s.state()["font_idx"] == "6", f"Ctrl+Y did not redo font size: {s.state()['font_idx']}"
            print("[10/14] Stable live-preview Font Size dropdown (hover, Esc revert, commit, undo, audit=0): PASS")
        finally:
            s.close()

        # Verify app-scoped persistence file location (NO fastc/ coupling!)
        state_file = sdir / "musicplayer" / "state.ini"
        assert state_file.exists(), f"expected app-named state file at {state_file}"
        assert not (sdir / "fastc" / "musicplayer.ini").exists(), "state must not live under fastc/"

        # 9. Restart persistence + Rename resilience (content-hash fallback + auto-heal!)
        renamed_cjk = mdir / "リネーム後_renamed.wav"
        shutil.move(str(f_cjk), str(renamed_cjk))

        s2 = FastCSession(env)
        try:
            s2.wait_scan(4)
            w2 = s2.widgets()
            # Playlist should still have all 3 tracks, AND the renamed CJK track should keep BOTH
            # its playlist slot and its cropped runtime (00:09 instead of 00:11)!
            pl_labels = [w2[f"pn_{i}"]["label"] for i in range(3)]
            assert any("リネーム後_renamed.wav" in lbl and "[trim]" not in lbl for lbl in pl_labels), (
                f"rename resilience failed to preserve clean playlist name: {pl_labels}"
            )
            assert any("Playlist (3 " in t and "00:09" in t for t in s2.texts()), (
                f"rename resilience failed to preserve crop duration: {s2.texts()}"
            )
            # And state.ini should have auto-healed the renamed filename AND persisted 18 px font size
            assert s2.state()["font_idx"] == "6", f"persisted font_idx=6 (18 px) not restored across restart: {s2.state()['font_idx']}"
            saved_txt = state_file.read_text(encoding="utf-8")
            assert "リネーム後_renamed.wav" in saved_txt, f"state.ini did not auto-heal renamed track:\n{saved_txt}"
            print("[11/14] Persistence across restarts (playlist, crop, font size) & rename auto-healing: PASS")

            # 11b. Drop loose external audio file into listing -> dedupe -> play -> persist across restart -> clear on folder switch
            ext_dir = root_tmp / "ext_drops"
            ext_dir.mkdir()
            ext_wav = ext_dir / "pinned_bonus.wav"
            write_wav(ext_wav, 3.0, 523.25)
            drop_ext = s2.cmd(f"input drop {ext_wav}")
            assert "handled=1" in drop_ext, f"dropping external audio file failed: {drop_ext}"
            s2.step(3)
            assert any("Music (5 " in t for t in s2.texts()), f"dropped external file not added to library: {s2.texts()}"
            w_ext = s2.widgets()
            ext_row_key = next((k for k, v in w_ext.items() if k.startswith("ln_") and "pinned_bonus.wav" in v["label"]), None)
            assert ext_row_key is not None, f"pinned_bonus.wav row missing from widgets: {w_ext}"
            # Re-dropping the exact same file must not duplicate it
            drop_dup = s2.cmd(f"input drop {ext_wav}")
            assert "handled=0" in drop_dup, f"duplicate drop should be ignored: {drop_dup}"
            s2.step(2)
            assert any("Music (5 " in t for t in s2.texts()), f"duplicate drop changed track count: {s2.texts()}"
            # Single-click play on the external dropped track works seamlessly
            er = w_ext[ext_row_key]
            s2.cmd(f"input click {er['cx']} {er['cy']}")
            s2.step(4)
            assert "pinned_bonus.wav" in s2.state()["title_buf"], f"external track did not start playing: {s2.state()['title_buf']}"
        finally:
            s2.close()

        # Verify ext\t persisted in state.ini and reloads across restart, then test missing-file detection + prune + folder switch
        saved_ext = state_file.read_text(encoding="utf-8")
        assert f"ext\t{ext_wav.resolve()}" in saved_ext, f"state.ini missing ext entry:\n{saved_ext}"
        s2_ext = FastCSession(env)
        try:
            s2_ext.wait_scan(5)
            assert any("pinned_bonus.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
                "persisted external file did not survive restart"
            )
            # Delete pinned_bonus.wav on disk while running -> background verify detects it as missing!
            ext_wav.unlink()
            vr = s2_ext.cmd("input verify-media")
            assert "verify_submitted=1" in vr, f"verify-media failed: {vr}"
            detected = False
            for _ in range(25):
                s2_ext.step(2)
                if any("missing" in t for t in s2_ext.texts()):
                    detected = True
                    break
                time.sleep(0.02)
            assert detected, f"deleted external file was not detected as missing: {s2_ext.texts()}"
            assert "mp_miss_prune" in s2_ext.widgets(), f"Remove Missing button did not appear: {list(s2_ext.widgets().keys())}"
            assert "issues=0" in s2_ext.cmd("audit layout"), f"missing-file notice bar failed layout audit: {s2_ext.cmd('audit layout')}"
            # Clicking the missing row reports File not found cleanly without crashing
            w_m = s2_ext.widgets()
            miss_k = next(k for k, v in w_m.items() if k.startswith("ln_") and "pinned_bonus.wav" in v["label"])
            s2_ext.cmd(f"input click {w_m[miss_k]['cx']} {w_m[miss_k]['cy']}")
            s2_ext.step(3)
            assert any("File not found:" in t for t in s2_ext.texts()), f"expected File not found banner: {s2_ext.texts()}"
            # Restoring the file on disk and clicking it auto-heals missing -> 0 and plays immediately!
            write_wav(ext_wav, 3.0, 523.25)
            s2_ext.cmd(f"input click {w_m[miss_k]['cx']} {w_m[miss_k]['cy']}")
            s2_ext.step(4)
            assert "pinned_bonus.wav" in s2_ext.state()["title_buf"], f"restored file failed to play: {s2_ext.state()['title_buf']}"
            assert "mp_miss_prune" not in s2_ext.widgets(), "notice bar should disappear once file is restored"
            # Delete again, verify missing, click Remove Missing -> Ctrl+Z restores -> Ctrl+Y prunes again
            ext_wav.unlink()
            s2_ext.cmd("input verify-media")
            for _ in range(25):
                s2_ext.step(2)
                if "mp_miss_prune" in s2_ext.widgets():
                    break
                time.sleep(0.02)
            assert "mp_miss_prune" in s2_ext.widgets(), "expected Remove Missing button after second delete"
            s2_ext.cmd("input click-widget mp_miss_prune")
            s2_ext.step(3)
            assert "mp_miss_prune" not in s2_ext.widgets(), "Remove Missing button should clear after pruning"
            assert not any("pinned_bonus.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
                "pruned missing track still present in library"
            )
            # Undo Remove Missing -> brings missing track back; Redo -> prunes again!
            s2_ext.ctrl_key("z")
            s2_ext.step(2)
            assert "mp_miss_prune" in s2_ext.widgets(), "Ctrl+Z did not undo Remove Missing"
            s2_ext.ctrl_key("y")
            s2_ext.step(2)
            assert "mp_miss_prune" not in s2_ext.widgets(), "Ctrl+Y did not redo Remove Missing"

            # Auto-heal when a pinned external file is MOVED into music_dir (zero duplicates, zero missing!)
            movable_ext = ext_dir / "moved_into_lib.wav"
            write_wav(movable_ext, 2.0, 660.0)
            assert "handled=1" in s2_ext.cmd(f"input drop {movable_ext}")
            s2_ext.step(3)
            # Move it from ext_dir into mdir (the active music directory!)
            moved_dest = mdir / "moved_into_lib.wav"
            shutil.move(str(movable_ext), str(moved_dest))
            s2_ext.cmd("input verify-media")
            healed_ok = False
            for _ in range(25):
                s2_ext.step(2)
                saved_now = state_file.read_text(encoding="utf-8")
                if "moved_into_lib.wav" not in saved_now and "mp_miss_prune" not in s2_ext.widgets():
                    # Confirm it is still present once (not duplicated, not missing!) in library
                    matches = [v["label"] for k, v in s2_ext.widgets().items()
                               if k.startswith("ln_") and "moved_into_lib.wav" in v["label"]]
                    if len(matches) == 1:
                        healed_ok = True
                        break
                time.sleep(0.02)
            assert healed_ok, f"moving pinned external file into music_dir did not auto-heal cleanly: {s2_ext.texts()}"
            moved_dest.unlink()
            s2_ext.cmd("input verify-media")
            for _ in range(25):
                s2_ext.step(2)
                if "mp_miss_prune" in s2_ext.widgets():
                    break
                time.sleep(0.02)
            s2_ext.cmd("input click-widget mp_miss_prune")
            s2_ext.step(3)

            # Drop a FOLDER directly onto the Playlist pane -> expands its audio files into Playlist + Ctrl+Z / Ctrl+Y!
            album_dir = root_tmp / "dropped_album"
            album_dir.mkdir()
            write_wav(album_dir / "01_intro.wav", 2.0, 440.0)
            write_wav(album_dir / "02_outro.wav", 3.0, 554.37)
            w_pl = s2_ext.widgets()
            pl_hdr = w_pl["mp_pl_clr"]
            pl_drop_x = pl_hdr["cx"] - 40
            pl_drop_y = pl_hdr["cy"] + 60
            pl_before_n = sum(1 for k in w_pl if k.startswith("pn_"))
            drop_alb = s2_ext.cmd(f"input drop-at {pl_drop_x} {pl_drop_y} {album_dir}")
            assert "handled=1" in drop_alb, f"dropping folder onto playlist failed: {drop_alb}"
            s2_ext.step(3)
            w_pl_after = s2_ext.widgets()
            pl_labels_after = [v["label"] for k, v in w_pl_after.items() if k.startswith("pn_")]
            assert any("01_intro.wav" in lbl for lbl in pl_labels_after) and any("02_outro.wav" in lbl for lbl in pl_labels_after), (
                f"folder dropped onto playlist did not add its tracks: {pl_labels_after}"
            )
            # music_dir must NOT have switched (original tracks still in library alongside pinned album tracks)
            assert any("alpha_track.wav" in v["label"] for k, v in w_pl_after.items() if k.startswith("ln_")), (
                "dropping folder onto playlist should NOT replace music_dir"
            )
            # Ctrl+Z undoes the entire folder-onto-playlist drop atomically; Ctrl+Y redoes it!
            s2_ext.ctrl_key("z")
            s2_ext.step(3)
            pl_after_undo = [v["label"] for k, v in s2_ext.widgets().items() if k.startswith("pn_")]
            assert len(pl_after_undo) == pl_before_n and not any("01_intro.wav" in lbl for lbl in pl_after_undo), (
                f"Ctrl+Z did not undo folder-onto-playlist drop: {pl_after_undo}"
            )
            s2_ext.ctrl_key("y")
            s2_ext.step(3)
            pl_after_redo = [v["label"] for k, v in s2_ext.widgets().items() if k.startswith("pn_")]
            assert any("01_intro.wav" in lbl for lbl in pl_after_redo) and any("02_outro.wav" in lbl for lbl in pl_after_redo), (
                f"Ctrl+Y did not redo folder-onto-playlist drop: {pl_after_redo}"
            )

            # Dropping a folder onto the Library switches music_dir AND is undoable/redoable with Ctrl+Z / Ctrl+Y!
            drop_sub = s2_ext.cmd(f"input drop {mdir / 'sub'}")
            assert "handled=1" in drop_sub, f"folder switch drop failed: {drop_sub}"
            s2_ext.wait_scan(1)
            assert not any("01_intro.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
                "switching folder should clear pinned external files"
            )
            s2_ext.ctrl_key("z")
            s2_ext.wait_scan(6)  # 4 mdir tracks + 2 restored album tracks!
            assert any("alpha_track.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
                "Ctrl+Z did not undo folder drop back to previous music_dir"
            )
            s2_ext.ctrl_key("y")
            s2_ext.wait_scan(1)
            print("[11b/14] Drag-drop folder->playlist, auto-heal on move into music_dir & full Undo/Redo: PASS")
        finally:
            s2_ext.close()

        # 10b. Automatic Deadspace Auto-Crop + Explicit Clear Crop Override Persistence
        sil_dir = root_tmp / "sil_music"
        sil_state = root_tmp / "sil_state"
        sil_dir.mkdir()
        sil_state.mkdir()
        # 1.5s lead silence + 2.0s tone + 1.5s trail silence = 5.0s full -> ~2.7s after auto-crop (0.35s margin each side)
        write_wav_padded(sil_dir / "padded_intro_outro.wav", 1.5, 2.0, 1.5, 440.0)
        env_sil = os.environ.copy()
        env_sil["MUSICPLAYER_DIR"] = str(sil_dir)
        env_sil["XDG_STATE_HOME"] = str(sil_state)
        env_sil["FASTC_NO_CLANG"] = "1"
        s_auto = FastCSession(env_sil)
        try:
            s_auto.wait_scan(1)
            w_a = s_auto.widgets()
            r0 = w_a["ln_0"]
            s_auto.cmd(f"input click {r0['cx']} {r0['cy']}")
            # Wait briefly for background MediaAnalyze to finish waveform + tail auto-crop
            auto_ok = False
            for _ in range(30):
                s_auto.step(2)
                w_a = s_auto.widgets()
                if not w_a["mp_crop_clr"]["disabled"] and any("/ 00:03" in t for t in s_auto.texts()):
                    auto_ok = True
                    break
                time.sleep(0.02)
            assert auto_ok, f"auto-crop deadspace did not trim 5s padded track to ~3s: {s_auto.texts()}"
            # Hover Clear Crop to inspect audio strength popover (zero overlap, no auto/instruction filler)
            cc = s_auto.widgets()["mp_crop_clr"]
            s_auto.cmd(f"input move {cc['cx']} {cc['cy']}")
            s_auto.step(2)
            pop_texts = s_auto.texts()
            assert any(t.startswith("In ") and "Out " in t for t in pop_texts), f"wave popover missing In/Out readout: {pop_texts}"
            assert not any("(auto)" in t for t in pop_texts), f"popover should not show (auto): {pop_texts}"
            assert not any("drag [ ]" in t.lower() for t in pop_texts), f"popover should not show instructions: {pop_texts}"
            assert "issues=0" in s_auto.cmd("audit layout"), f"crop popover overlap detected: {s_auto.cmd('audit layout')}"
            # Click Clear Crop -> restores full 00:05 and writes explicit nocrop override
            s_auto.cmd("input click-widget mp_crop_clr")
            s_auto.step(3)
            assert s_auto.widgets()["mp_crop_clr"]["disabled"], "Clear Crop should disable after clearing auto-crop"
            assert any("/ 00:05" in t for t in s_auto.texts()), f"Clear Crop did not restore 00:05 full length: {s_auto.texts()}"
        finally:
            s_auto.close()

        # Re-open fresh session: explicit Clear Crop override must persist and NOT re-apply auto-crop!
        s_auto2 = FastCSession(env_sil)
        try:
            s_auto2.wait_scan(1)
            r0 = s_auto2.widgets()["ln_0"]
            s_auto2.cmd(f"input click {r0['cx']} {r0['cy']}")
            for _ in range(10):
                s_auto2.step(2)
                time.sleep(0.02)
            assert s_auto2.widgets()["mp_crop_clr"]["disabled"], "auto-crop must NOT re-apply after explicit Clear Crop!"
            assert any("/ 00:05" in t for t in s_auto2.texts()), f"cleared track should stay 00:05: {s_auto2.texts()}"
            # Command Palette: run "Auto-Crop Deadspace" -> re-enables auto-crop & undoable via Ctrl+Z!
            s_auto2.ctrl_key("p")
            s_auto2.cmd("input text Auto-Crop")
            s_auto2.step(2)
            s_auto2.cmd("input key enter")
            recrop_ok = False
            for _ in range(25):
                s_auto2.step(2)
                if not s_auto2.widgets()["mp_crop_clr"]["disabled"] and any("/ 00:03" in t for t in s_auto2.texts()):
                    recrop_ok = True
                    break
                time.sleep(0.02)
            assert recrop_ok, f"Auto-Crop Deadspace command failed to re-apply trim: {s_auto2.texts()}"
            s_auto2.ctrl_key("z")
            s_auto2.step(2)
            assert s_auto2.widgets()["mp_crop_clr"]["disabled"], "Ctrl+Z did not undo Auto-Crop Deadspace!"
            assert any("/ 00:05" in t for t in s_auto2.texts()), f"Ctrl+Z did not restore 00:05: {s_auto2.texts()}"
            print("[11/13] Auto-crop deadspace (0.35s margin), Blick wave graph, Clear Crop persistence & palette Auto-Crop + undo: PASS")
        finally:
            s_auto2.close()

        # 10. Arbitrary-size library (> MEDIA_WINDOW_ROWS = 128) with virtualized O(visible) scroll
        big_dir = root_tmp / "big_music"
        big_state = root_tmp / "big_state"
        big_dir.mkdir()
        big_state.mkdir()
        # 3.0s valid 8 kHz mono 8-bit WAV (~24 KB each) so tracks never hit EOF mid-hotkey-test
        n_samp = 24000
        wav_hdr = struct.pack("<4sI4s4sIHHIIHH4sI",
                              b"RIFF", 36 + n_samp, b"WAVE", b"fmt ", 16,
                              1, 1, 8000, 8000, 1, 8, b"data", n_samp)
        tiny_wav = wav_hdr + bytes([140, 116] * (n_samp // 2))
        for idx in range(260):
            (big_dir / f"track_{idx:04d}.wav").write_bytes(tiny_wav)
        env_big = os.environ.copy()
        env_big["MUSICPLAYER_DIR"] = str(big_dir)
        env_big["XDG_STATE_HOME"] = str(big_state)
        env_big["FASTC_NO_CLANG"] = "1"
        s3 = FastCSession(env_big)
        try:
            s3.wait_scan(260)
            # Smooth sub-pixel scrolling + OS scroll speed config (FASTC_SCROLL_LINES=7)
            s3.cmd("input key home")
            s3.step(18)
            assert abs(float(s3.state()["lib_scroll_px"])) < 0.5, f"Home smooth scroll did not settle: {s3.state()['lib_scroll_px']}"
            s3.cmd("input move 200 300")
            s3.cmd("input scroll 0 -1")
            s3.step(1)
            px1 = float(s3.state()["lib_scroll_px"])
            tgt1 = float(s3.state()["lib_scroll_target"])
            assert 0.5 < px1 < tgt1, f"Scroll should glide smoothly (0 < px < target), got px={px1} target={tgt1}"
            s3.step(20)
            px_end = float(s3.state()["lib_scroll_px"])
            assert abs(px_end - tgt1) < 1.0, f"Smooth scroll did not settle to target: px={px_end} target={tgt1}"
            # Verify FASTC_SCROLL_LINES=7 scales wheel distance cleanly
            env_fast = env_big.copy()
            env_fast["FASTC_SCROLL_LINES"] = "7"
            s_fast = FastCSession(env_fast)
            try:
                s_fast.wait_scan(260)
                s_fast.cmd("input move 200 300")
                s_fast.cmd("input scroll 0 -1")
                s_fast.step(1)
                tgt_fast = float(s_fast.state()["lib_scroll_target"])
                assert tgt_fast > tgt1 * 1.9, f"FASTC_SCROLL_LINES=7 did not scale scroll distance: default={tgt1} vs fast={tgt_fast}"
            finally:
                s_fast.close()

            # Scroll past row 128 using mouse wheel over library list
            s3.cmd("input move 200 300")
            for _ in range(55):
                s3.cmd("input scroll 0 -1")
                s3.step(1)
            s3.step(18)
            assert int(s3.state()["lib_scroll"]) >= 130, f"failed to scroll past window 128: {s3.state()['lib_scroll']}"

            # Home / End / PageUp / PageDown list navigation via shared keymap
            s3.cmd("input key home")
            s3.step(2)
            assert int(s3.state()["lib_scroll"]) == 0, f"Home failed to jump to top: {s3.state()['lib_scroll']}"
            s3.cmd("input key pagedown")
            s3.step(2)
            pg1 = int(s3.state()["lib_scroll"])
            assert pg1 >= 10, f"PageDown did not advance by a page: {pg1}"
            s3.cmd("input key pageup")
            s3.step(2)
            assert int(s3.state()["lib_scroll"]) == 0, f"PageUp did not return to top: {s3.state()['lib_scroll']}"
            s3.cmd("input key end")
            s3.step(2)
            end_scroll = int(s3.state()["lib_scroll"])
            assert end_scroll >= 200, f"End did not jump to bottom: {end_scroll}"

            # Right-side scrollbar thumb drag: sits cleanly between Date column and + transfer gutter
            s3.cmd("input key home")
            s3.step(2)
            w3 = s3.widgets()
            sb_x = w3["ld_0"]["x"] + w3["ld_0"]["w"] + 5
            sb_y_top = w3["ld_0"]["y"] + 10
            sb_y_mid = sb_y_top + 240
            # Verify scrollbar sits strictly left of the + transfer gutter (zero interference!)
            assert sb_x + 5 < w3["lg_0"]["x"], f"Scrollbar overlaps + gutter: sb_x={sb_x} vs lg_0={w3['lg_0']}"
            s3.cmd(f"input mousedown {sb_x} {sb_y_top}")
            s3.step(1)
            s3.cmd(f"input move {sb_x} {sb_y_mid}")
            s3.step(1)
            s3.cmd(f"input mouseup {sb_x} {sb_y_mid}")
            s3.step(2)
            assert int(s3.state()["lib_scroll"]) > 40, f"Scrollbar drag failed: {s3.state()['lib_scroll']}"
            assert any("Playlist (0" in t for t in s3.texts()), "Scrollbar drag accidentally added to Playlist!"

            # Full-row click on Length & Date columns plays the song directly
            s3.cmd("input click-widget ll_1")
            s3.step(3)
            t_len = s3.state()["title_buf"]
            assert "track_" in t_len, f"Clicking Length column did not play track: {t_len}"
            s3.cmd("input click-widget ld_2")
            s3.step(3)
            t_date = s3.state()["title_buf"]
            assert "track_" in t_date and t_date != t_len, f"Clicking Date column did not switch track: {t_date} vs {t_len}"

            # YouTube-style hotkeys: K play/pause, Up/Down volume, M mute, R repeat, / filter + Esc unfocus
            vol0 = float(s3.state()["volume"])
            s3.cmd("input key down")
            s3.step(2)
            vol1 = float(s3.state()["volume"])
            assert vol1 < vol0 - 0.03, f"Down key did not decrease volume: {vol0} -> {vol1}"
            s3.cmd("input key up")
            s3.step(2)
            assert abs(float(s3.state()["volume"]) - vol0) < 0.02, "Up key did not restore volume"
            s3.cmd("input key k")
            s3.step(2)
            assert "[Paused]" in s3.state()["title_buf"], f"K hotkey did not pause: {s3.state()['title_buf']}"
            s3.cmd("input key k")
            s3.step(2)
            assert "[Paused]" not in s3.state()["title_buf"], f"K hotkey did not resume: {s3.state()['title_buf']}"
            s3.cmd("input key r")
            s3.step(2)
            assert int(s3.state()["loop_mode"]) == 1, f"R hotkey did not cycle loop: {s3.state()['loop_mode']}"
            s3.cmd("input key m")
            s3.step(2)
            assert int(s3.state()["muted"]) == 1, "M hotkey did not toggle mute"
            s3.cmd("input key /")
            s3.step(2)
            s3.cmd("input text k")
            s3.step(2)
            assert s3.state()["filter_buf"].strip('"') == "k", f"'/' did not focus filter box: {s3.state()['filter_buf']}"
            assert "[Paused]" not in s3.state()["title_buf"], "Typing 'k' in filter box leaked to K pause hotkey!"
            s3.cmd("input key esc")
            s3.step(2)
            s3.cmd("input key k")
            s3.step(2)
            assert "[Paused]" in s3.state()["title_buf"], "Esc did not unfocus filter box for K hotkey!"

            # Max font size (22 px) scaling layout audit (main UI + Command Palette + Folder Picker)
            s3.cmd("input click-widget mp_font_dd")
            s3.step(2)
            s3.cmd("input click-widget mp_font_dd:22 px")
            s3.step(3)
            audit_big = s3.cmd("audit layout")
            assert "issues=0" in audit_big, f"22px big library layout audit failed: {audit_big}"
            s3.ctrl_key("p")
            s3.step(2)
            audit_pal22 = s3.cmd("audit layout")
            assert "issues=0" in audit_pal22, f"22px palette layout audit failed: {audit_pal22}"
            s3.cmd("input key esc")
            s3.step(1)
            s3.ctrl_key("o")
            s3.step(2)
            audit_fld22 = s3.cmd("audit layout")
            assert "issues=0" in audit_fld22, f"22px folder picker layout audit failed: {audit_fld22}"
            s3.cmd("input key esc")
            s3.step(1)

            # 11b. Seamless context transitions, Library auto-scroll, remove-next & playback Undo/Redo!
            s3.cmd("input click-widget mp_font_dd")
            s3.step(2)
            s3.cmd("input click-widget mp_font_dd:14 px")
            s3.step(3)
            # Clear filter and jump to top of 260-track library
            if "mp_flt_clr" in s3.widgets():
                s3.cmd("input click-widget mp_flt_clr")
                s3.step(2)
            s3.cmd("input key home")
            s3.step(16)
            # Play row 0 (track A) in Library, then switch to row 1 (track B), then Ctrl+Z -> back to track A!
            w3 = s3.widgets()
            t_a_name = w3["ln_0"]["label"].lstrip("\u25b8 ")
            t_b_name = w3["ln_1"]["label"].lstrip("\u25b8 ")
            s3.cmd("input click-widget ln_0")
            s3.step(3)
            assert t_a_name in s3.state()["title_buf"], f"expected {t_a_name} playing: {s3.state()['title_buf']}"
            assert any("LIBRARY" in t for t in s3.texts()), "expected LIBRARY badge"
            s3.cmd("input click-widget ln_1")
            s3.step(3)
            assert t_b_name in s3.state()["title_buf"], f"expected {t_b_name} playing: {s3.state()['title_buf']}"
            # Undo track switch -> returns to track A! Redo -> back to track B!
            s3.ctrl_key("z")
            assert t_a_name in s3.state()["title_buf"], f"Ctrl+Z did not undo track switch back to {t_a_name}: {s3.state()['title_buf']}"
            s3.ctrl_key("y")
            assert t_b_name in s3.state()["title_buf"], f"Ctrl+Y did not redo track switch to {t_b_name}: {s3.state()['title_buf']}"
            # Pause via K -> Ctrl+Z resumes -> Ctrl+Y pauses again
            s3.cmd("input key k")
            s3.step(2)
            assert "[Paused]" in s3.state()["title_buf"], "K did not pause"
            s3.ctrl_key("z")
            assert "[Paused]" not in s3.state()["title_buf"], "Ctrl+Z did not undo pause state"
            s3.ctrl_key("y")
            assert "[Paused]" in s3.state()["title_buf"], "Ctrl+Y did not redo pause state"
            s3.cmd("input key k")  # resume
            s3.step(2)

            # Adding currently playing Library track (ln_1 = track B) to Playlist shifts context to PLAYLIST seamlessly!
            s3.cmd("input click-widget lg_1")
            s3.step(3)
            assert any("PLAYLIST" in t for t in s3.texts()), f"Adding playing song did not shift context to PLAYLIST: {s3.texts()[:12]}"
            assert t_b_name in s3.state()["title_buf"], f"Adding playing song interrupted/changed track: {s3.state()['title_buf']}"
            # Undo add -> removes from playlist AND shifts context seamlessly back to LIBRARY!
            s3.ctrl_key("z")
            assert any("LIBRARY" in t for t in s3.texts()), f"Ctrl+Z add did not shift back to LIBRARY: {s3.texts()[:12]}"
            assert t_b_name in s3.state()["title_buf"], "Ctrl+Z add changed active track"
            s3.ctrl_key("y")  # re-add track B -> PLAYLIST (1)
            assert any("PLAYLIST" in t for t in s3.texts()), "Ctrl+Y did not restore PLAYLIST context"

            # Add track A (lg_0) as 2nd playlist item: Playlist = [track B (playing), track A]
            s3.cmd("input click-widget lg_0")
            s3.step(3)
            assert any("Playlist (2 " in t for t in s3.texts()), f"expected 2 tracks in playlist: {s3.texts()[:12]}"
            # Remove currently playing song (px_0 = track B) -> MUST advance to next playlist song (track A)!
            s3.cmd("input click-widget px_0")
            s3.step(3)
            assert any("Playlist (1 " in t for t in s3.texts()), "expected 1 track remaining after remove"
            assert any("PLAYLIST" in t for t in s3.texts()), "expected PLAYLIST context to remain active"
            assert t_a_name in s3.state()["title_buf"], f"Removing playing song did not advance to next playlist song {t_a_name}: {s3.state()['title_buf']}"
            # Undo remove -> restores track B AND resumes playing track B!
            s3.ctrl_key("z")
            assert any("Playlist (2 " in t for t in s3.texts()), "Ctrl+Z did not restore removed playlist track"
            assert t_b_name in s3.state()["title_buf"], f"Ctrl+Z remove did not restore playing track {t_b_name}: {s3.state()['title_buf']}"

            # Scroll Library far away to the bottom (row 200+) so track B (row 1) is completely off-screen!
            s3.cmd("input move 200 300")
            s3.step(1)
            s3.cmd("input key end")
            s3.step(18)
            assert int(s3.state()["lib_scroll"]) >= 200, f"failed to scroll library away: {s3.state()['lib_scroll']}"
            # Clear Playlist while playing track B from Playlist -> seamless shift to LIBRARY + auto-scroll Library into view!
            s3.cmd("input click-widget mp_pl_clr")
            s3.step(20)
            assert any("LIBRARY" in t for t in s3.texts()), f"Clear Playlist did not shift to LIBRARY: {s3.texts()[:12]}"
            assert t_b_name in s3.state()["title_buf"], f"Clear Playlist changed active track: {s3.state()['title_buf']}"
            assert int(s3.state()["lib_scroll"]) <= 5, f"Clear Playlist did not auto-scroll Library to show playing song: {s3.state()['lib_scroll']}"

            # Undo Clear -> restores Playlist [B, A], remove A (px_1) so only B remains, scroll Library far away,
            # then remove LAST playing song B (px_0) -> seamless shift to LIBRARY + auto-scroll Library into view!
            s3.ctrl_key("z")
            s3.step(3)
            assert any("PLAYLIST" in t for t in s3.texts()), "Ctrl+Z Clear did not restore PLAYLIST context"
            s3.cmd("input click-widget px_1")
            s3.step(3)
            assert any("Playlist (1 " in t for t in s3.texts()), "expected 1 song left in playlist"
            s3.cmd("input move 200 300")
            s3.step(1)
            s3.cmd("input key end")
            s3.step(18)
            assert int(s3.state()["lib_scroll"]) >= 200, "failed to scroll library to bottom before removing last song"
            s3.cmd("input click-widget px_0")
            s3.step(20)
            assert any("Playlist (0 " in t for t in s3.texts()), "removing last song did not empty playlist"
            assert any("LIBRARY" in t for t in s3.texts()), f"removing last playing song did not shift to LIBRARY: {s3.texts()[:12]}"
            assert t_b_name in s3.state()["title_buf"], f"removing last playing song changed track: {s3.state()['title_buf']}"
            assert int(s3.state()["lib_scroll"]) <= 5, f"removing last playing song did not auto-scroll Library: {s3.state()['lib_scroll']}"
            print("[11/13] 260-track scroll, seamless add/clear/remove-next/remove-last + auto-scroll, playback Undo/Redo & 22px audit=0: PASS")
        finally:
            s3.close()

        # 12. 500-track CBR MP3 fast two-phase scan + persistent meta.tsv cache regression test
        mp3_dir = root_tmp / "mp3_500"
        mp3_state = root_tmp / "mp3_500_state"
        mp3_dir.mkdir()
        mp3_state.mkdir()
        mp3_frame = b"\xff\xfb\xb0\x00" + (b"\x00" * 622)  # MPEG1 L3 192kbps 44.1kHz (626B)
        base_mp3 = mp3_dir / "track_0000.mp3"
        base_mp3.write_bytes(mp3_frame * 6890)  # ~4.3 MB (~3 min CBR MP3 without Xing tag)
        for i in range(1, 500):
            os.link(base_mp3, mp3_dir / f"track_{i:04d}.mp3")
        env_500 = env.copy()
        env_500["MUSICPLAYER_DIR"] = str(mp3_dir)
        env_500["XDG_STATE_HOME"] = str(mp3_state)

        t_cold = time.perf_counter()
        s4 = FastCSession(env_500)
        try:
            s4.wait_scan(500)
            cold_vis_ms = (time.perf_counter() - t_cold) * 1000.0
            assert cold_vis_ms < 1500.0, f"500-MP3 cold first-visible took too long: {cold_vis_ms:.1f}ms"
            got_full = False
            for _ in range(120):
                s4.step(2)
                if any("Music (500 · 24:" in t or "Music (500 · 25:" in t for t in s4.texts()):
                    got_full = True
                    break
                time.sleep(0.01)
            assert got_full, f"500-MP3 Phase 2 durations did not complete: {s4.texts()[:8]}"
            audit_500 = s4.cmd("audit layout")
            assert "issues=0" in audit_500, f"500-MP3 layout audit failed: {audit_500}"
        finally:
            s4.close()

        meta_cache = mp3_state / "musicplayer" / "meta.tsv"
        assert meta_cache.exists() and meta_cache.stat().st_size > 10000, f"meta.tsv cache missing: {meta_cache}"

        t_warm = time.perf_counter()
        s5 = FastCSession(env_500)
        try:
            got_warm = False
            for _ in range(40):
                s5.step(2)
                if any("Music (500 · 24:" in t or "Music (500 · 25:" in t for t in s5.texts()):
                    got_warm = True
                    break
                time.sleep(0.01)
            warm_ms = (time.perf_counter() - t_warm) * 1000.0
            assert got_warm, f"500-MP3 warm cache did not load durations: {s5.texts()[:8]}"
            assert warm_ms < 1000.0, f"500-MP3 warm cached load took too long: {warm_ms:.1f}ms"
            print(f"[12/13] 500-MP3 phased scan (cold={cold_vis_ms:.0f}ms, warm={warm_ms:.0f}ms) & meta.tsv cache: PASS")
        finally:
            s5.close()

        # 13. Standalone export binary smoke test (if built, or build via make export)
        standalone_bin = ROOT / "bin" / "musicplayer"
        if standalone_bin.exists():
            res = subprocess.run(
                [str(standalone_bin), "--headless", "--dir", str(mdir), "--frames", "8"],
                cwd=ROOT, env=env, capture_output=True, text=True, timeout=15,
            )
            assert res.returncode == 0, f"standalone export failed: rc={res.returncode} stderr={res.stderr}"
            print("[13/13] Standalone export binary (--headless --dir --frames 8): PASS")
        else:
            print("[13/13] Standalone export binary not built yet (skipped in fast test): SKIP")

    print("MusicPlayer tests: ALL PASS")


if __name__ == "__main__":
    run_tests()
