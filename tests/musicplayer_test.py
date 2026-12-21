#!/usr/bin/env python3
"""End-to-end headless tests for FastC's Zero-Latency Music Player (apps/musicplayer)."""
import argparse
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
    write_wav_padded(path, 0, dur_sec, 0, freq, rate)


def write_wav_padded(path: Path, lead_sil: float, tone_dur: float, trail_sil: float,
                     freq: float, rate: int = 48000):
    write_pcm(path, tone_dur, freq, rate, lead_sil, trail_sil, wav=True)


def write_pcm(path: Path, dur_sec: float, freq: float, rate: int = 48000,
              lead=0, trail=0, *, wav=False):
    counts = [int(sec * rate) for sec in (lead, dur_sec, trail)]
    size = sum(counts) * 4
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as f:
        if wav:
            f.write(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + size, b"WAVE",
                                b"fmt ", 16, 1, 2, rate, rate * 4, 4, 16, b"data", size))
            f.flush()
        subprocess.run([ROOT / "bin/fc_pcm", *map(str, counts), str(rate), str(freq)],
                       stdout=f, check=True, timeout=5)


class FastCSession:
    def __init__(self, env):
        run_env = dict(env)
        run_env.setdefault("FASTC_NO_UPDATE_CHECK", "1")
        self.proc = subprocess.Popen(
            [str(FASTC_BIN), "--app", "apps/musicplayer", "--headless", "--no-watch", "--stdio"],
            cwd=ROOT,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=run_env,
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
            if any((f"Music ({expected_count} " in t or f"ライブラリ ({expected_count} " in t) for t in txts):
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




def synchsafe(n: int) -> bytes:
    return bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])

def id3v23_frame(fid: str, payload: bytes) -> bytes:
    return fid.encode("ascii") + struct.pack(">IH", len(payload), 0) + payload

def id3v24_frame(fid: str, payload: bytes) -> bytes:
    return fid.encode("ascii") + synchsafe(len(payload)) + b"\x00\x00" + payload

def write_tagged_mp3(path: Path, version: int, frames: list):
    body = b"".join(frames)
    tag = b"ID3" + bytes([version, 0, 0]) + synchsafe(len(body)) + body
    mp3_frame = b"\xFF\xFB\x90\x00" + (b"\x00" * 413)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(tag + mp3_frame * 24)

def write_tagged_flac(path: Path, comments: list):
    # STREAMINFO: 44100 Hz, 2 ch, 16-bit, 88200 total samples (2.0s)
    rate = 44100
    total = 88200
    si = bytearray(34)
    si[0:4] = struct.pack(">HH", 4096, 4096)
    val = (rate << 44) | (1 << 41) | (15 << 36) | total
    si[10:18] = val.to_bytes(8, "big")
    vc = bytearray()
    vendor = b"fastc-test"
    vc += struct.pack("<I", len(vendor)) + vendor
    vc += struct.pack("<I", len(comments))
    for c in comments:
        cb = c.encode("utf-8")
        vc += struct.pack("<I", len(cb)) + cb
    b0 = bytes([0x00, 0x00, 0x00, 34]) + bytes(si)
    vlen = len(vc)
    b1 = bytes([0x84, (vlen >> 16) & 0xFF, (vlen >> 8) & 0xFF, vlen & 0xFF]) + bytes(vc)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"fLaC" + b0 + b1)

def write_tagged_wav(path: Path, dur_sec: float, info_pairs: list):
    write_wav(path, dur_sec, 440.0)
    info = bytearray(b"INFO")
    for k, v in info_pairs:
        vb = v.encode("utf-8") + b"\x00"
        info += k.encode("ascii") + struct.pack("<I", len(vb)) + vb
        if len(vb) & 1:
            info += b"\x00"
    list_chunk = b"LIST" + struct.pack("<I", len(info)) + bytes(info)
    raw = bytearray(path.read_bytes()) + list_chunk
    struct.pack_into("<I", raw, 4, len(raw) - 8)
    path.write_bytes(bytes(raw))


# 1) SMF Type 1 MIDI (.mid) with title + tempo + A4 note
def write_test_midi(path: Path):
    t0 = bytearray()
    t0 += b"\x00\xFF\x03\x09OPL Theme"
    t0 += b"\x00\xFF\x51\x03\x07\xA1\x20"  # 500000 us = 120 BPM
    t0 += b"\x00\xFF\x2F\x00"
    t1 = bytearray()
    t1 += b"\x00\xC0\x00"                 # Piano
    t1 += b"\x00\x90\x45\x64"             # Note On A4 vel 100
    t1 += b"\x87\x40\x80\x45\x00"         # +960 ticks (1.0s at 480tpqn, 120bpm) Note Off
    t1 += b"\x00\xFF\x2F\x00"
    hdr = b"MThd" + struct.pack(">IHHH", 6, 1, 2, 480)
    c0 = b"MTrk" + struct.pack(">I", len(t0)) + bytes(t0)
    c1 = b"MTrk" + struct.pack(">I", len(t1)) + bytes(t1)
    path.write_bytes(hdr + c0 + c1)


def make_base_env(root_tmp: Path, tag: str = ""):
    suffix = f"_{tag}" if tag else ""
    mdir = root_tmp / f"music{suffix}"
    sdir = root_tmp / f"state{suffix}"
    mdir.mkdir(parents=True, exist_ok=True)
    sdir.mkdir(parents=True, exist_ok=True)
    f_cjk = mdir / "日本語曲.wav"
    f_cyr = mdir / "Кириллица_трек.wav"
    f_eng = mdir / "alpha_track.wav"
    f_pcm = mdir / "sub" / "raw_clip.pcm"
    write_wav(f_eng, 3.0, 261.6)
    write_wav(f_cyr, 5.0, 329.6)
    write_wav(f_cjk, 4.0, 440.0)
    write_pcm(f_pcm, 2.0, 523.2)
    base_t = 1700000000
    os.utime(f_eng, (base_t + 100, base_t + 100))
    os.utime(f_pcm, (base_t + 200, base_t + 200))
    os.utime(f_cyr, (base_t + 300, base_t + 300))
    os.utime(f_cjk, (base_t + 400, base_t + 400))
    env = os.environ.copy()
    env["MUSICPLAYER_DIR"] = str(mdir)
    env["XDG_STATE_HOME"] = str(sdir)
    env["FASTC_NO_CLANG"] = "1"
    return mdir, sdir, env, f_cjk


def make_isolated_env(root_tmp: Path, name: str):
    mdir = root_tmp / f"{name}_music"
    sdir = root_tmp / f"{name}_state"
    mdir.mkdir(parents=True, exist_ok=True)
    sdir.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["MUSICPLAYER_DIR"] = str(mdir)
    env["XDG_STATE_HOME"] = str(sdir)
    env["FASTC_NO_CLANG"] = "1"
    return env


def shard_core(root_tmp: Path):
    mdir, sdir, env, f_cjk = make_base_env(root_tmp, 'core')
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
        # Default Minimal profile shows only Name column; -5s/+5s and Norm are tucked into Options
        assert "mp_sort_tag_name" in w and "mp_sort_date" not in w and "mp_sort_len" not in w, (
            f"Minimal profile should show only Name column: {list(w.keys())}"
        )
        assert "mp_back5" not in w and "mp_fwd5" not in w and "mp_norm" not in w, (
            f"-5s/+5s and Norm should not clutter main transport bar by default: {list(w.keys())}"
        )
        assert "mp_options_btn" in w and "mp_ver_btn" in w, f"Options gear or version button missing: {list(w.keys())}"
        # Transfer gutter must sit to the right of Library column, next to split with >=10px buffer
        assert w["lg_0"]["x"] > w["mp_sort_tag_name"]["x"], f"transfer gutter should be next to split: {w['lg_0']} vs {w['mp_sort_tag_name']}"
        labels = [w[f"ln_{i}"]["label"] for i in range(4)]
        assert "日本語曲.wav" in labels, f"CJK filename missing: {labels}"
        assert "Кириллица_трек.wav" in labels, f"Cyrillic filename missing: {labels}"
        assert "raw_clip.pcm" in labels, f"PCM file missing: {labels}"
        assert "alpha_track.wav" in labels, f"English WAV missing: {labels}"
        print("[1/13] CJK/Cyrillic/WAV/PCM scan, idle time/knob, subtle pad & audit=0: PASS")

        # 2. Right-click Name header -> enable Filename, Length, Date -> test column sorting, Modified toggle & resize + undo
        nm_w = w["mp_sort_tag_name"]
        s.cmd(f"input rclick {nm_w['cx']} {nm_w['cy']}")
        s.step(2)
        for cbk in ("mp_cm_filename", "mp_cm_len", "mp_cm_date", "mp_cm_tag_name"):
            s.cmd(f"input click-widget {cbk}")
            s.step(1)
        s.cmd("input key esc")
        s.step(2)
        s.cmd("input click-widget mp_sort_filename")
        s.step(2)
        assert "Filename" in s.widgets()["mp_sort_filename"]["label"], f"expected Filename header: {s.widgets()['mp_sort_filename']}"
        w = s.widgets()
        assert w["ln_0"]["label"] == "alpha_track.wav", f"expected alpha_track.wav first by name asc, got {w['ln_0']}"

        s.cmd("input click-widget mp_sort_len")
        s.step(2)
        w = s.widgets()
        assert w["ln_0"]["label"] == "Кириллица_трек.wav", f"expected 5s track first by length desc, got {w['ln_0']}"

        # Right-click Date header -> open Column Chooser menu -> switch Added -> Modified (newest first: 日本語曲.wav)
        dt_w = w["mp_sort_date"]
        s.cmd(f"input rclick {dt_w['cx']} {dt_w['cy']}")
        s.step(2)
        w = s.widgets()
        assert "mp_cm_dmode" in w, f"right-click header did not open column menu: {list(w.keys())}"
        s.cmd("input click-widget mp_cm_dmode")
        s.step(2)
        s.cmd("input key esc")
        s.step(2)
        s.cmd("input click-widget mp_sort_date")
        s.step(2)
        w = s.widgets()
        assert "Modified" in w["mp_sort_date"]["label"], f"column menu did not switch to Modified: {w['mp_sort_date']}"
        assert w["ln_0"]["label"] == "日本語曲.wav", f"expected newest modified first, got {w['ln_0']}"

        # Drag column divider between Name and Length + Ctrl+Z undo
        col_before = w["mp_sort_len"]["w"]
        div_x = w["mp_sort_len"]["x"] - 3
        div_y = w["mp_sort_len"]["cy"]
        s.cmd(f"input mousedown {div_x} {div_y}")
        s.step(1)
        s.cmd(f"input move {div_x - 30} {div_y}")
        s.step(1)
        s.cmd(f"input mouseup {div_x - 30} {div_y}")
        s.step(2)
        col_after = s.widgets()["mp_sort_len"]["w"]
        assert col_after > col_before + 20, f"Name|Length column drag failed: {col_before} -> {col_after}"
        s.ctrl_key("z")
        col_undone = s.widgets()["mp_sort_len"]["w"]
        assert abs(col_undone - col_before) <= 1, f"column resize undo failed: {col_undone} vs {col_before}"

        # Drag Length|Date divider right by +20px: Filename stays fixed while Length grows and Date shrinks 1:1
        w = s.widgets()
        name_w_before = w["mp_sort_filename"]["w"]
        len_before = w["mp_sort_len"]["w"]
        date_before = w["mp_sort_date"]["w"]
        dd_x = w["mp_sort_date"]["x"] - 3
        dd_y = w["mp_sort_date"]["cy"]
        s.cmd(f"input mousedown {dd_x} {dd_y}")
        s.step(1)
        s.cmd(f"input move {dd_x + 20} {dd_y}")
        s.step(1)
        s.cmd(f"input mouseup {dd_x + 20} {dd_y}")
        s.step(2)
        w_after_dd = s.widgets()
        assert abs(w_after_dd["mp_sort_filename"]["w"] - name_w_before) <= 1, (
            f"Length|Date drag must not shift Filename column: {name_w_before} -> {w_after_dd['mp_sort_filename']['w']}"
        )
        assert w_after_dd["mp_sort_date"]["w"] < date_before - 15, "Date column should shrink"
        assert w_after_dd["mp_sort_len"]["w"] > len_before + 15, "Length column should grow 1:1"
        s.ctrl_key("z")
        assert abs(s.widgets()["mp_sort_date"]["w"] - date_before) <= 1, "Length|Date drag undo failed"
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

        # 9a-2. Command Palette: scrollbar, wheel scrolling while hovered, gap-click safety, mouse click & fuzzy match
        s.ctrl_key("p")
        s.step(2)
        w_pal = s.widgets()
        assert "mp_m_pal__sb" in w_pal, f"Command Palette scrollbar missing: {list(w_pal.keys())}"
        assert "mp_m_pal__r0" in w_pal and "mp_m_pal__r1" in w_pal
        assert "issues=0" in s.cmd("audit layout"), f"Command Palette layout audit failed: {s.cmd('audit layout')}"
        # Clicking non-interactive header/padding inside the Command Palette card must NOT dismiss the modal!
        hdr_x = w_pal["mp_m_pal__r0"]["x"] + 20
        hdr_y = w_pal["mp_m_pal__close"]["cy"]
        s.cmd(f"input click {hdr_x} {hdr_y}")
        s.step(2)
        assert s.state()["modal"] == "2", "Clicking header inside Command Palette wrongly dismissed modal!"
        # Hovering row 2 and scrolling wheel down must scroll the list (NOT snap back to row 2!)
        r2 = w_pal["mp_m_pal__r2"]
        s.cmd(f"input move {r2['cx']} {r2['cy']}")
        s.step(1)
        s.cmd("input scroll 0 -3")
        s.step(2)
        w_pal_sc = s.widgets()
        assert "mp_m_pal__r0" not in w_pal_sc, f"Wheel down did not scroll Command Palette: {list(w_pal_sc.keys())}"
        # Clicking near bottom of scrollbar smoothly jumps to the bottom of the 40 commands/settings!
        sb = w_pal_sc["mp_m_pal__sb"]
        s.cmd(f"input click {sb['cx']} {sb['y'] + sb['h'] - 8}")
        s.step(14)
        w_pal_bot = s.widgets()
        assert "mp_m_pal__dd1009" in w_pal_bot or any(k.startswith("mp_m_pal__r3") for k in w_pal_bot), (
            f"Clicking bottom of Command Palette scrollbar did not jump to bottom: {list(w_pal_bot.keys())}"
        )
        # Multi-word out-of-order fuzzy search ("crop clear" -> "Clear Song Crop") + mouse click execution!
        s.cmd("input text crop clear")
        s.step(2)
        assert any("Clear Song Crop" in t for t in s.texts()), f"Out-of-order fuzzy search failed: {s.texts()[:20]}"
        w_pal_q = s.widgets()
        assert "mp_m_pal__r0" in w_pal_q, f"Filtered palette row 0 missing: {list(w_pal_q.keys())}"
        s.cmd("input click-widget mp_m_pal__r0")
        s.step(2)
        assert s.state()["modal"] == "0", "Clicking Command Palette row did not execute & close modal"
        # Reopen Command Palette: test History Back ("crop clear") & Forward, plus inline setting widgets (checkbox, slider, dropdown)!
        s.ctrl_key("p")
        s.step(2)
        assert "mp_m_pal__hback" in s.widgets(), f"History back button missing: {list(s.widgets().keys())}"
        s.cmd("input click-widget mp_m_pal__hback")
        s.step(2)
        assert s.state()["palette_query"].strip('"') == "crop clear", (
            f"History Back did not restore 'crop clear': {s.state()['palette_query']}"
        )
        s.cmd("input click-widget mp_m_pal__hfwd")
        s.step(2)
        assert s.state()["palette_query"].strip('"') == "", (
            f"History Forward did not restore empty draft: {s.state()['palette_query']}"
        )
        # Filter to inline setting widgets ("setting"): verify Volume slider, Shuffle checkbox, Theme dropdown!
        s.cmd("input text setting")
        s.step(2)
        w_pal_set = s.widgets()
        assert "mp_m_pal__sl1001" in w_pal_set, f"Inline Volume slider missing in palette: {list(w_pal_set.keys())}"
        assert "mp_m_pal__cb1003" in w_pal_set, f"Inline Shuffle checkbox missing in palette: {list(w_pal_set.keys())}"
        assert "mp_m_pal__dd1007" in w_pal_set, f"Inline Theme dropdown missing in palette: {list(w_pal_set.keys())}"
        shuf_before = s.state()["shuffle"]
        s.cmd("input click-widget mp_m_pal__cb1003")
        s.step(2)
        assert s.state()["modal"] == "2", "Toggling inline checkbox should keep Command Palette open"
        assert s.state()["shuffle"] != shuf_before, "Inline Shuffle checkbox did not toggle shuffle state"
        # Restore shuffle & close palette
        s.cmd("input click-widget mp_m_pal__cb1003")
        s.step(2)
        s.cmd("input key esc")
        s.step(2)
        assert s.state()["modal"] == "0"
        print("[9/14] Command Palette (scrollbar, wheel, mouse, inline settings, history, fuzzy), Folder Picker & drag-drop: PASS")

        # 9b. Options modal: Live-preview Font Size dropdown + Seek Buttons toggle + MIDI button (audit=0)
        s.cmd("input click-widget mp_options_btn")
        s.step(2)
        assert "mp_opt_seek_btns" in s.widgets() and "mp_opt_midi" in s.widgets(), (
            f"Options modal missing expected controls: {list(s.widgets().keys())}"
        )
        # Toggle -5s/+5s seek buttons ON -> verify they appear, then Ctrl+Z reverts OFF
        s.cmd("input click-widget mp_opt_seek_btns")
        s.step(2)
        assert "mp_back5" in s.widgets() and "mp_fwd5" in s.widgets(), "Show -5s/+5s toggle did not show seek buttons"
        s.ctrl_key("z")
        s.step(2)
        assert "mp_back5" not in s.widgets() and "mp_fwd5" not in s.widgets(), "Ctrl+Z did not hide seek buttons"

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
        s.cmd("input key esc")
        s.step(2)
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
    finally:
        s2.close()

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


    # 17. Active song persistence across restarts (Library, mid-track position, cued paused, Space resume,
    #     undo baseline, Playlist source + rename-resilient hash restore, and deleted-file idle fallback)
    rp_dir = root_tmp / "resume_play_music"
    rp_dir.mkdir()
    rp_state = root_tmp / "resume_play_state"
    rp_state.mkdir()
    write_wav(rp_dir / "01_alpha.wav", 8.0, 261.63)
    write_wav(rp_dir / "02_beta.wav",  8.0, 329.63)
    write_wav(rp_dir / "03_gamma.wav", 8.0, 392.00)

    env_rp = dict(env)
    env_rp["MUSICPLAYER_DIR"] = str(rp_dir)
    env_rp["XDG_STATE_HOME"] = str(rp_state)
    srp1 = FastCSession(env_rp)
    try:
        srp1.wait_scan(3)
        srp1.cmd("input click-widget mp_sort_tag_name")
        srp1.step(2)
        # Play 02_beta.wav (row 1), seek to ~50% (~4s), then close
        srp1.cmd("input click-widget ln_1")
        srp1.step(4)
        assert "02_beta.wav" in srp1.state()["title_buf"], f"expected 02_beta.wav playing: {srp1.state()['title_buf']}"
        w_rp = srp1.widgets()
        time_tx = next(x for x, _, t in srp1.texts_pos() if " / " in t)
        s_x = 5 + 3
        s_w = (time_tx - 12) - s_x
        bar_x = s_x + 10
        bar_w = s_w - 20
        rail_y = w_rp["mp_crop_clr"]["y"] - 5 + 8
        srp1.cmd(f"input click {int(bar_x + bar_w * 0.50)} {rail_y}")
        srp1.step(3)
        assert any(("00:03 /" in t or "00:04 /" in t or "00:05 /" in t) for t in srp1.texts()), (
            f"seek to ~4s failed: {srp1.texts()[:20]}"
        )
    finally:
        srp1.close()

    rp_ini = rp_state / "musicplayer" / "state.ini"
    rp_txt = rp_ini.read_text(encoding="utf-8")
    assert "\nplay\t1\t-1\t" in rp_txt and "02_beta.wav" in rp_txt, f"state.ini missing saved Library play line:\n{rp_txt}"
    assert "\t0.000\t02_beta.wav" in rp_txt, f"state.ini must not persist non-zero scrubber offset:\n{rp_txt}"

    # Restart without MUSICPLAYER_DIR: restores 02_beta.wav cued & paused at 00:00 (NOT mid-track ~4s)!
    env_rp_resume = dict(env)
    env_rp_resume.pop("MUSICPLAYER_DIR", None)
    env_rp_resume["XDG_STATE_HOME"] = str(rp_state)
    srp2 = FastCSession(env_rp_resume)
    try:
        srp2.wait_scan(3)
        for _ in range(15):
            srp2.step(2)
            if "02_beta.wav" in srp2.state()["title_buf"]:
                break
            time.sleep(0.02)
        tb = srp2.state()["title_buf"]
        assert "02_beta.wav" in tb and "[Paused]" in tb, f"saved track not restored cued & paused: {tb}"
        assert any("00:00 /" in t for t in srp2.texts()), (
            f"restored track must start at beginning (00:00), not scrubber offset: {srp2.texts()[:20]}"
        )
        assert "issues=0" in srp2.cmd("audit layout"), f"restored song layout audit failed: {srp2.cmd('audit layout')}"
        # Space resumes playback cleanly
        srp2.cmd("input key space")
        srp2.step(3)
        assert "[Paused]" not in srp2.state()["title_buf"], f"Space failed to resume restored track: {srp2.state()['title_buf']}"
        # Click 03_gamma.wav, then Ctrl+Z returns to 02_beta.wav (baseline snapshot captured restored track!)
        w_srp2 = srp2.widgets()
        gamma_k = next(k for k, v in w_srp2.items() if k.startswith("ln_") and "03_gamma.wav" in v["label"])
        alpha_k = next(k for k, v in w_srp2.items() if k.startswith("ln_") and "01_alpha.wav" in v["label"])
        gamma_idx = gamma_k.split("_", 1)[1]
        alpha_idx = alpha_k.split("_", 1)[1]
        srp2.cmd(f"input click-widget {gamma_k}")
        srp2.step(3)
        assert "03_gamma.wav" in srp2.state()["title_buf"], f"expected 03_gamma.wav: {srp2.state()['title_buf']}"
        srp2.ctrl_key("z")
        srp2.step(3)
        assert "02_beta.wav" in srp2.state()["title_buf"], f"Ctrl+Z after restored track failed: {srp2.state()['title_buf']}"

        # Toggle "Auto-Play on Launch" in Command Palette (+ verify Ctrl+Z / Ctrl+Y undo!)
        srp2.ctrl_key("p")
        srp2.cmd("input text Auto-Play on Launch")
        srp2.step(2)
        srp2.cmd("input key enter")
        srp2.step(2)
        assert srp2.state()["autoplay_on_launch"] == "1", f"Auto-Play toggle failed: {srp2.state()['autoplay_on_launch']}"
        srp2.ctrl_key("z")
        srp2.step(2)
        assert srp2.state()["autoplay_on_launch"] == "0", "Ctrl+Z did not undo Auto-Play toggle"
        srp2.ctrl_key("y")
        srp2.step(2)
        assert srp2.state()["autoplay_on_launch"] == "1", "Ctrl+Y did not redo Auto-Play toggle"
        srp2.cmd("input key esc")
        srp2.step(2)

        # Add 01_alpha.wav & 03_gamma.wav to Playlist, play 03_gamma.wav from Playlist (pn_1), then close
        srp2.cmd(f"input click-widget lg_{alpha_idx}")
        srp2.step(2)
        srp2.cmd(f"input click-widget lg_{gamma_idx}")
        srp2.step(2)
        srp2.cmd("input click-widget pn_1")
        srp2.step(4)
        assert "03_gamma.wav" in srp2.state()["title_buf"]
    finally:
        srp2.close()

    rp_txt2 = rp_ini.read_text(encoding="utf-8")
    assert "\nplay\t2\t1\t" in rp_txt2 and "03_gamma.wav" in rp_txt2, f"state.ini missing saved Playlist play line:\n{rp_txt2}"
    assert "\nautoplay\t1\n" in rp_txt2, f"state.ini missing autoplay=1:\n{rp_txt2}"

    # Rename 03_gamma.wav while closed -> restart restores 03_gamma_renamed.wav via content hash AND auto-plays!
    (rp_dir / "03_gamma.wav").rename(rp_dir / "03_gamma_renamed.wav")
    srp3 = FastCSession(env_rp_resume)
    try:
        srp3.wait_scan(3)
        for _ in range(30):
            srp3.step(2)
            if "03_gamma_renamed.wav" in srp3.state()["title_buf"]:
                break
            time.sleep(0.02)
        tb3 = srp3.state()["title_buf"]
        assert "03_gamma_renamed.wav" in tb3 and "[Paused]" not in tb3, (
            f"renamed saved playlist track did not restore & auto-play on launch: {tb3}"
        )
        assert srp3.state()["autoplay_on_launch"] == "1", "autoplay_on_launch did not persist across restart"
    finally:
        srp3.close()

    # Delete saved track while closed -> restart stays cleanly idle with zero startup error banner!
    (rp_dir / "03_gamma_renamed.wav").unlink()
    srp4 = FastCSession(env_rp_resume)
    try:
        srp4.wait_scan(2)
        srp4.step(4)
        tb4 = srp4.state()["title_buf"]
        assert "03_gamma_renamed.wav" not in tb4, f"deleted track should not be active: {tb4}"
        assert not any("File not found:" in t for t in srp4.texts()), (
            f"deleted saved track should not show startup error banner: {srp4.texts()[:20]}"
        )
        # Updater modal: Clear buttons for Custom Update Server Override & Personal Access Key
        srp4.cmd("input click-widget mp_ver_btn")
        srp4.step(2)
        if "mp_upd_clear_url" in srp4.widgets():
            srp4.cmd("input click-widget mp_upd_clear_url")
            srp4.step(1)
        if "mp_upd_clear_tok" in srp4.widgets():
            srp4.cmd("input click-widget mp_upd_clear_tok")
            srp4.step(1)
        srp4.cmd("input click-widget mp_upd_url_tb")
        srp4.step(1)
        srp4.cmd("input text http://127.0.0.1:47155/mp")
        srp4.step(1)
        srp4.cmd("input click-widget mp_upd_tok_tb")
        srp4.step(1)
        srp4.cmd("input text tok_abc")
        srp4.step(2)
        wu = srp4.widgets()
        assert "mp_upd_clear_url" in wu and "mp_upd_clear_tok" in wu, (
            f"Expected Clear buttons in updater modal: {sorted(k for k in wu if k.startswith('mp_upd_'))}"
        )
        assert "issues=0" in srp4.cmd("audit layout"), "Updater modal layout audit failed with Clear buttons"
        srp4.cmd("input click-widget mp_upd_clear_url")
        srp4.step(1)
        srp4.cmd("input click-widget mp_upd_clear_tok")
        srp4.step(2)
        wu2 = srp4.widgets()
        assert wu2["mp_upd_url_tb"]["label"] == "" and wu2["mp_upd_tok_tb"]["label"] == "", (
            f"Clear buttons did not empty updater textboxes: {wu2.get('mp_upd_url_tb')} {wu2.get('mp_upd_tok_tb')}"
        )
        assert "mp_upd_clear_url" not in wu2 and "mp_upd_clear_tok" not in wu2
        assert "issues=0" in srp4.cmd("audit layout"), "Updater modal layout audit failed after Clear"
        srp4.cmd("input key esc")
        srp4.step(2)

        # Quick Guide / Help Card: '?' button, F1 toggle, Esc dismiss, Command Palette & Got it
        srp4.cmd("input click-widget mp_help_btn")
        srp4.step(2)
        assert srp4.state()["modal"] == "6", f"Help button did not open Quick Guide: {srp4.state()['modal']}"
        assert "issues=0" in srp4.cmd("audit layout"), f"Quick Guide layout audit failed: {srp4.cmd('audit layout')}"
        srp4.cmd("input key f1")
        srp4.step(2)
        assert srp4.state()["modal"] == "0", "F1 did not dismiss Quick Guide"
        srp4.cmd("input key f1")
        srp4.step(2)
        assert srp4.state()["modal"] == "6", "F1 did not reopen Quick Guide"
        srp4.cmd("input click-widget mp_h_done")
        srp4.step(2)
        assert srp4.state()["modal"] == "0", "Got it button did not close Quick Guide"
        srp4.ctrl_key("p")
        srp4.step(2)
        srp4.cmd("input text Quick Guide")
        srp4.step(2)
        srp4.cmd("input key enter")
        srp4.step(2)
        assert srp4.state()["modal"] == "6", "Command Palette Quick Guide did not open modal"
        srp4.cmd("input key esc")
        srp4.step(2)
        assert srp4.state()["modal"] == "0", "Esc did not close Quick Guide"

        # Shift+/ (+ '?' WM_CHAR on same OR next frame) must open Quick Guide cleanly with ZERO flicker!
        srp4.cmd("input keydown shift")
        srp4.cmd("input key /")
        srp4.cmd("input text ?")
        srp4.step(1)
        srp4.cmd("input keyup shift")
        srp4.step(2)
        assert srp4.state()["modal"] == "6", f"Shift+/ flickered or failed to open Quick Guide: {srp4.state()['modal']}"
        # Delayed '?' text char (e.g. WM_CHAR arriving one frame after WM_KEYDOWN) must NOT close Quick Guide!
        srp4.cmd("input text ?")
        srp4.step(2)
        assert srp4.state()["modal"] == "6", "Trailing '?' WM_CHAR should not double-toggle Quick Guide"
        # Bare '/' while Quick Guide is open must NOT close it
        srp4.cmd("input key /")
        srp4.step(2)
        assert srp4.state()["modal"] == "6", "Bare '/' should not close Quick Guide"
        # Shift+/ again closes Quick Guide cleanly (even if '?' WM_CHAR accompanies it)
        srp4.cmd("input keydown shift")
        srp4.cmd("input key /")
        srp4.cmd("input text ?")
        srp4.step(1)
        srp4.cmd("input keyup shift")
        srp4.step(2)
        assert srp4.state()["modal"] == "0", f"Shift+/ did not close Quick Guide: {srp4.state()['modal']}"
        # Bare '/' when closed focuses Search filter (NOT Help) and typing '?' inside Search stays in Search
        srp4.cmd("input key /")
        srp4.step(2)
        assert srp4.state()["modal"] == "0", "Bare '/' opened Help instead of Search"
        srp4.cmd("input keydown shift")
        srp4.cmd("input key /")
        srp4.cmd("input text ?")
        srp4.step(1)
        srp4.cmd("input keyup shift")
        srp4.step(2)
        assert srp4.state()["modal"] == "0", "Typing '?' in focused Search filter must not open Help"
        assert "?" in srp4.state()["filter_buf"], f"'?' did not type into Search filter: {srp4.state()['filter_buf']}"
        srp4.cmd("input key backspace")
        srp4.cmd("input key esc")
        srp4.step(2)
        print("[17/17] Active song persistence + Updater Clear + Quick Guide Help Card (F1/Shift+/?/Search): PASS")
    finally:
        srp4.close()



def shard_media(root_tmp: Path):
    mdir, sdir, env, _ = make_base_env(root_tmp, 'dd')
    state_file = sdir / 'musicplayer' / 'state.ini'
    s2 = FastCSession(env)
    try:
        s2.wait_scan(4)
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

        # User-added (external) songs show a remove '×' button (folder songs do NOT) and support full Ctrl+Z / Ctrl+Y!
        w_ext_rm = s2_ext.widgets()
        intro_row_idx = next(
            int(k.split("_", 1)[1]) for k, v in w_ext_rm.items()
            if k.startswith("ln_") and "01_intro.wav" in v["label"]
        )
        alpha_row_idx = next(
            int(k.split("_", 1)[1]) for k, v in w_ext_rm.items()
            if k.startswith("ln_") and "alpha_track.wav" in v["label"]
        )
        assert f"lx_{intro_row_idx}" in w_ext_rm, f"External song missing remove button: {sorted(k for k in w_ext_rm if k.startswith('lx_'))}"
        assert f"lx_{alpha_row_idx}" not in w_ext_rm, "Folder-backed music_dir song must NOT have a remove button!"
        assert "issues=0" in s2_ext.cmd("audit layout"), f"Layout audit failed with external remove column: {s2_ext.cmd('audit layout')}"
        s2_ext.cmd(f"input click-widget lx_{intro_row_idx}")
        s2_ext.step(3)
        assert (album_dir / "01_intro.wav").exists(), "Removing an added song must NEVER delete the file on disk"
        assert not any("01_intro.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
            "Clicking lx_<row> did not remove external song from Library"
        )
        assert not any("01_intro.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("pn_")), (
            "Removing external song should also remove its Playlist reference"
        )
        assert "Removed added song" in s2_ext.state()["toast_text"], f"Expected removal toast: {s2_ext.state()['toast_text']}"
        assert "issues=0" in s2_ext.cmd("audit layout"), f"Layout audit failed while removal toast visible: {s2_ext.cmd('audit layout')}"
        # Ctrl+Z restores removed external song & playlist entry; Ctrl+Y removes again; then Ctrl+Z keeps it for folder switch test
        s2_ext.ctrl_key("z")
        s2_ext.step(3)
        assert any("01_intro.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
            "Ctrl+Z did not restore removed external song"
        )
        s2_ext.ctrl_key("y")
        s2_ext.step(3)
        assert not any("01_intro.wav" in v["label"] for k, v in s2_ext.widgets().items() if k.startswith("ln_")), (
            "Ctrl+Y did not re-remove external song"
        )
        s2_ext.ctrl_key("z")
        s2_ext.step(3)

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

        # Right-side scrollbar thumb drag: sits cleanly between Library column and + transfer gutter
        s3.cmd("input key home")
        w3 = {}
        for _ in range(15):
            s3.step(2)
            w3 = s3.widgets()
            if "ln_0" in w3 and "lg_0" in w3:
                break
        assert "ln_0" in w3 and "lg_0" in w3, f"row 0 did not reload after Home: {list(w3.keys())[:20]}"
        sb_x = w3["ln_0"]["x"] + w3["ln_0"]["w"] + 5
        sb_y_top = w3["ln_0"]["y"] + 10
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

        # Clicking rows plays the song directly
        s3.cmd("input click-widget ln_1")
        s3.step(3)
        t_len = s3.state()["title_buf"]
        assert "track_" in t_len, f"Clicking row 1 did not play track: {t_len}"
        s3.cmd("input click-widget ln_2")
        s3.step(3)
        t_date = s3.state()["title_buf"]
        assert "track_" in t_date and t_date != t_len, f"Clicking row 2 did not switch track: {t_date} vs {t_len}"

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

        # Max font size (22 px) scaling layout audit (main UI + Options + Command Palette + Folder Picker)
        s3.cmd("input click-widget mp_options_btn")
        s3.step(2)
        s3.cmd("input click-widget mp_font_dd")
        s3.step(2)
        s3.cmd("input click-widget mp_font_dd:22 px")
        s3.step(3)
        s3.cmd("input key esc")
        s3.step(2)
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
        s3.cmd("input click-widget mp_options_btn")
        s3.step(2)
        s3.cmd("input click-widget mp_font_dd")
        s3.step(2)
        s3.cmd("input click-widget mp_font_dd:14 px")
        s3.step(3)
        s3.cmd("input key esc")
        s3.step(2)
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


    # 16. Auto-crop silence/no-glitch + pathological corrupt/bomb files stress test
    edge_dir = root_tmp / "edge_cases"
    edge_state = root_tmp / "edge_state"
    edge_dir.mkdir(parents=True, exist_ok=True)
    edge_state.mkdir(parents=True, exist_ok=True)

    # 16a) WAV with 1.5s leading silence + 1.0s 440Hz tone + 1.5s trailing silence (4.0s total)
    sr_e = 48000
    lead_s = b"\x00\x00" * (sr_e * 3 // 2)
    tone_s = bytearray()
    for i in range(sr_e):
        sv = int(16000 * math.sin(2.0 * math.pi * 440.0 * i / sr_e))
        tone_s += struct.pack("<h", sv)
    trail_s = b"\x00\x00" * (sr_e * 3 // 2)
    pcm_e = lead_s + bytes(tone_s) + trail_s
    wav_e = struct.pack("<4sI4s4sIHHIIHH4sI",
                        b"RIFF", 36 + len(pcm_e), b"WAVE", b"fmt ", 16,
                        1, 1, sr_e, sr_e * 2, 2, 16, b"data", len(pcm_e)) + pcm_e
    (edge_dir / "01_padded_tone.wav").write_bytes(wav_e)

    # 16b) Pathological files: 0-byte, random garbage, 142-year MIDI duration bomb, corrupt MP4/WebM/Opus
    (edge_dir / "02_empty.mp3").write_bytes(b"")
    (edge_dir / "03_garbage.opus").write_bytes(b"OggS" + b"\xFF" * 64)
    (edge_dir / "04_corrupt.m4a").write_bytes(b"\x00\x00\x00\x18ftypM4A \x00\x00\x00\x00" + b"\xFF" * 40)
    (edge_dir / "05_corrupt.webm").write_bytes(b"\x1A\x45\xDF\xA3\xFF\xFF\xFF\xFF" + b"\x00" * 32)
    # 142-year MIDI duration bomb: 1 tpqn, max tempo 16,777,215 us/qn, max VLQ delta 0x0FFFFFFF
    bomb_t0 = b"\x00\xFF\x51\x03\xFF\xFF\xFF\xFF\xFF\xFF\x7F\x90\x45\x64\x00\x80\x45\x00\x00\xFF\x2F\x00"
    bomb_mid = b"MThd" + struct.pack(">IHHH", 6, 0, 1, 1) + b"MTrk" + struct.pack(">I", len(bomb_t0)) + bomb_t0
    (edge_dir / "06_bomb.mid").write_bytes(bomb_mid)

    env_edge = dict(env)
    env_edge["MUSICPLAYER_DIR"] = str(edge_dir)
    env_edge["XDG_STATE_HOME"] = str(edge_state)
    t_edge = time.perf_counter()
    sedge = FastCSession(env_edge)
    try:
        sedge.wait_scan(6)
        edge_scan_ms = (time.perf_counter() - t_edge) * 1000.0
        assert edge_scan_ms < 2000.0, f"Pathological dir scan too slow: {edge_scan_ms:.1f}ms"
        for _ in range(40):
            sedge.step(2)
            if (edge_state / "musicplayer" / "meta.tsv").exists():
                break
            time.sleep(0.02)
        # Verify 142-year MIDI bomb duration is capped at <= 3600s
        medge = (edge_state / "musicplayer" / "meta.tsv").read_text(encoding="utf-8")
        for ln in medge.splitlines():
            if "06_bomb.mid" in ln:
                parts = ln.split("\t")
                dur_val = float(parts[2])
                assert 0.0 < dur_val <= 3600.01, f"MIDI bomb duration not capped: {dur_val}"

        # Sort by name so 01_padded_tone.wav is row 0; play it and verify auto-crop skips leading silence!
        sedge.cmd("input click-widget mp_sort_tag_name")
        sedge.step(2)
        sedge.cmd("input click-widget ln_0")
        for _ in range(30):
            sedge.step(2)
            if any("00:01" in t for t in sedge.texts()):
                break
            time.sleep(0.02)
        assert "01_padded_tone.wav" in sedge.state()["title_buf"], "Padded tone did not start playing"
        # Wait for full analysis + auto-crop to settle; effective duration should be ~1.2-1.4s (not 4.0s!)
        got_cropped_dur = False
        for _ in range(50):
            sedge.step(2)
            txts = sedge.texts()
            if any("/ 00:01" in t or "/ 00:02" in t for t in txts):
                got_cropped_dur = True
                break
            time.sleep(0.02)
        assert got_cropped_dur, f"Auto-crop did not trim 4.0s padded tone to ~1.3s: {sedge.texts()[:20]}"

        # Clear crop -> run explicit Auto-Crop Deadspace via Command Palette -> verify clean crop + still playing
        sedge.cmd("input click-widget mp_crop_clr")
        sedge.step(3)
        assert any("/ 00:04" in t for t in sedge.texts()), f"Clear Crop did not restore 00:04 duration: {sedge.texts()[:20]}"
        sedge.ctrl_key("p")
        sedge.step(2)
        sedge.cmd("input text Auto-Crop")
        sedge.step(2)
        sedge.cmd("input key enter")
        for _ in range(30):
            sedge.step(2)
            if any("/ 00:01" in t or "/ 00:02" in t for t in sedge.texts()):
                break
            time.sleep(0.02)
        assert any("/ 00:01" in t or "/ 00:02" in t for t in sedge.texts()), "Explicit Auto-Crop did not re-apply"
        assert "[Paused]" not in sedge.state()["title_buf"], f"Auto-Crop left playback stranded paused: {sedge.state()['title_buf']}"

        # Click corrupt files (0-byte MP3, bad Opus, corrupt M4A, corrupt WebM, bomb MIDI) -> zero crashes/hangs!
        for r_idx in (1, 2, 3, 4, 5):
            sedge.cmd(f"input click-widget ln_{r_idx}")
            sedge.step(3)
        # Click back to valid WAV -> still plays cleanly!
        sedge.cmd("input click-widget ln_0")
        sedge.step(4)
        assert "01_padded_tone.wav" in sedge.state()["title_buf"], "Valid track failed after clicking corrupt files"
        assert "issues=0" in sedge.cmd("audit layout"), "Edge-case layout audit failed"
        print(f"[16/16] Auto-crop glitch-free + pathological/corrupt files stress ({edge_scan_ms:.0f}ms): PASS")
    finally:
        sedge.close()


    # 12b. Launch-time file/folder args queue + auto-play as one undo/redo-able action
    args_music = root_tmp / "launch_args_music"
    args_state = root_tmp / "launch_args_state"
    args_extra = root_tmp / "launch_args_extra"
    args_music.mkdir(parents=True, exist_ok=True)
    args_state.mkdir(parents=True, exist_ok=True)
    args_extra.mkdir(parents=True, exist_ok=True)
    write_wav(args_music / "library_song.wav", 8.0, 440.0)
    write_wav(args_extra / "02_later.wav", 8.0, 329.6)
    write_wav(args_extra / "01_first.wav", 8.0, 261.6)
    write_wav(args_extra / "03_new.wav", 8.0, 493.9)
    env_launch = os.environ.copy()
    env_launch["MUSICPLAYER_DIR"] = str(args_music)
    env_launch["XDG_STATE_HOME"] = str(args_state)
    env_launch["FASTC_NO_CLANG"] = "1"
    s_launch = FastCSession(env_launch)
    try:
        s_launch.wait_scan(1)
        # Simulate `musicplayer <folder>`: append sorted audio files to Playlist and play the first.
        rep_args = s_launch.cmd(f"input file-args {args_extra}/01_first.wav|{args_extra}/02_later.wav")
        assert "file_args=1" in rep_args, f"startup file args failed: {rep_args}"
        s_launch.step(3)
        assert "01_first.wav" in s_launch.state()["title_buf"], (
            f"startup args did not play first file: {s_launch.state()['title_buf']}"
        )
        assert any("Playlist (2 " in t for t in s_launch.texts()), (
            f"startup args did not queue both files: {s_launch.texts()}"
        )
        assert any("01_first.wav" in v["label"] for k, v in s_launch.widgets().items() if k.startswith("ln_")), (
            "startup args did not pin external files in Library"
        )
        cursor_after_launch = s_launch.state()["media_undo_cursor"]
        rep_readd = s_launch.cmd(
            f"input file-args {args_extra}/01_first.wav|{args_extra}/02_later.wav"
        )
        assert "file_args=1" in rep_readd, f"repeat startup file args failed: {rep_readd}"
        s_launch.step(3)
        assert s_launch.state()["media_undo_cursor"] == cursor_after_launch, (
            f"Re-launching the same song created a duplicate undo event: "
            f"{cursor_after_launch} -> {s_launch.state()['media_undo_cursor']}"
        )
        assert any("Playlist (2 " in t for t in s_launch.texts()), (
            f"Re-launching the same song changed the playlist: {s_launch.texts()}"
        )
        # One Ctrl+Z undoes both the queue/library additions and the auto-play start.
        s_launch.ctrl_key("z")
        s_launch.step(3)
        assert "01_first.wav" not in s_launch.state()["title_buf"], (
            f"Ctrl+Z did not stop startup playback: {s_launch.state()['title_buf']}"
        )
        assert any("Playlist (0 " in t for t in s_launch.texts()), (
            f"Ctrl+Z did not undo startup playlist additions: {s_launch.texts()}"
        )
        assert not any("01_first.wav" in v["label"] or "02_later.wav" in v["label"]
                       for k, v in s_launch.widgets().items() if k.startswith("ln_")), (
            "Ctrl+Z did not remove startup-added external tracks from Library"
        )
        s_launch.ctrl_key("z")
        s_launch.step(2)
        assert "01_first.wav" not in s_launch.state()["title_buf"], (
            "Extra Ctrl+Z should be a no-op after undoing startup args"
        )
        s_launch.ctrl_key("y")
        s_launch.step(3)
        assert "01_first.wav" in s_launch.state()["title_buf"], (
            f"Ctrl+Y did not redo startup args playback: {s_launch.state()['title_buf']}"
        )
        assert any("Playlist (2 " in t for t in s_launch.texts()), (
            f"Ctrl+Y did not redo startup playlist additions: {s_launch.texts()}"
        )
        assert "issues=0" in s_launch.cmd("audit layout"), (
            f"Layout audit failed after startup args redo: {s_launch.cmd('audit layout')}"
        )
    finally:
        s_launch.close()

    # Relaunch with persisted playlist/playback + another startup file arg, then undo/redo:
    # undo restores the persisted session baseline, redo restores the newly launched track.
    s_launch2 = FastCSession(env_launch)
    try:
        s_launch2.wait_scan(3)
        s_launch2.step(4)
        assert any("Playlist (2 " in t for t in s_launch2.texts()), (
            f"persisted startup playlist missing: {s_launch2.texts()}"
        )
        rep_args2 = s_launch2.cmd(f"input file-args {args_extra}/03_new.wav")
        assert "file_args=1" in rep_args2, f"relaunch file arg failed: {rep_args2}"
        s_launch2.step(3)
        assert "03_new.wav" in s_launch2.state()["title_buf"], (
            f"relaunch file arg did not play: {s_launch2.state()['title_buf']}"
        )
        assert any("Playlist (3 " in t for t in s_launch2.texts()), (
            f"relaunch file arg did not queue: {s_launch2.texts()}"
        )
        s_launch2.ctrl_key("z")
        s_launch2.step(3)
        assert any("Playlist (2 " in t for t in s_launch2.texts()), (
            f"Ctrl+Z did not restore persisted playlist: {s_launch2.texts()}"
        )
        assert "03_new.wav" not in s_launch2.state()["title_buf"], (
            f"Ctrl+Z did not stop relaunch-added playback: {s_launch2.state()['title_buf']}"
        )
        s_launch2.ctrl_key("y")
        s_launch2.step(3)
        assert "03_new.wav" in s_launch2.state()["title_buf"], (
            f"Ctrl+Y did not redo relaunch playback: {s_launch2.state()['title_buf']}"
        )
        assert any("Playlist (3 " in t for t in s_launch2.texts()), (
            f"Ctrl+Y did not redo relaunch queue additions: {s_launch2.texts()}"
        )
        print("[12b/16] Launch-time file/folder args queue + single-step Undo/Redo: PASS")
    finally:
        s_launch2.close()

    mdir, _, env, _ = make_base_env(root_tmp, 'smoke')
    # 13. Standalone export binary smoke test (if built, or build via make export)
    standalone_bin = ROOT / "bin" / "musicplayer"
    if standalone_bin.exists():
        res = subprocess.run(
            [str(standalone_bin), "--headless", "--dir", str(mdir), "--frames", "8"],
            cwd=ROOT, env=env, capture_output=True, text=True, timeout=15,
        )
        assert res.returncode == 0, f"standalone export failed: rc={res.returncode} stderr={res.stderr}"

        # Positional folder arg: recursively append sorted audio files and play the first.
        arg_dir = root_tmp / "smoke_arg_folder"
        arg_dir.mkdir(parents=True, exist_ok=True)
        write_wav(arg_dir / "02_second.wav", 8.0, 329.6)
        write_wav(arg_dir / "01_first.wav", 8.0, 261.6)
        args_state = root_tmp / "state_smoke_args"
        args_state.mkdir(parents=True, exist_ok=True)
        env_args = dict(env)
        env_args["XDG_STATE_HOME"] = str(args_state)
        res_args = subprocess.run(
            [str(standalone_bin), "--headless", "--dir", str(mdir), "--frames", "60", str(arg_dir)],
            cwd=ROOT, env=env_args, capture_output=True, text=True, timeout=15,
        )
        assert res_args.returncode == 0, (
            f"standalone positional path failed: rc={res_args.returncode} stderr={res_args.stderr}"
        )
        args_ini = (args_state / "musicplayer" / "state.ini").read_text(encoding="utf-8")
        assert "\nplay\t2\t0\t" in args_ini and "01_first.wav" in args_ini, (
            f"standalone positional args did not play first queued file:\n{args_ini}"
        )
        assert "pl\t" in args_ini and "02_second.wav" in args_ini, (
            f"standalone positional args did not append recursively:\n{args_ini}"
        )

        # Single-instance handoff: a second launch forwards paths to the live owner and exits.
        handoff_music = root_tmp / "handoff_music"
        handoff_extra = root_tmp / "handoff_extra"
        handoff_state = root_tmp / "handoff_state"
        handoff_music.mkdir(parents=True, exist_ok=True)
        handoff_extra.mkdir(parents=True, exist_ok=True)
        handoff_state.mkdir(parents=True, exist_ok=True)
        write_wav(handoff_music / "lib.wav", 8.0, 440.0)
        write_wav(handoff_extra / "02_second.wav", 8.0, 329.6)
        write_wav(handoff_extra / "01_first.wav", 8.0, 261.6)
        env_handoff = dict(env)
        env_handoff["MUSICPLAYER_DIR"] = str(handoff_music)
        env_handoff["XDG_STATE_HOME"] = str(handoff_state)
        env_handoff["FASTC_NO_UPDATE_CHECK"] = "1"
        owner = subprocess.Popen(
            [str(standalone_bin), "--headless", "--single-instance", "--dir", str(handoff_music)],
            cwd=ROOT, env=env_handoff, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        sock_path = handoff_state / "musicplayer" / "instance.sock"
        try:
            for _ in range(100):
                if sock_path.exists() or owner.poll() is not None:
                    break
                time.sleep(0.02)
            assert owner.poll() is None and sock_path.exists(), (
                f"single-instance owner failed to start: rc={owner.poll()} socket={sock_path.exists()}"
            )
            send = subprocess.run(
                [str(standalone_bin), "--headless", "--single-instance", "--frames", "2",
                 "--dir", str(handoff_music), str(handoff_extra)],
                cwd=ROOT, env=env_handoff, capture_output=True, text=True, timeout=5,
            )
            assert send.returncode == 0, f"handoff sender failed: rc={send.returncode} stderr={send.stderr}"
            assert owner.poll() is None, "handoff sender must not replace the live owner"
            state_ini = handoff_state / "musicplayer" / "state.ini"
            got_forward = False
            for _ in range(80):
                if state_ini.exists():
                    txt = state_ini.read_text(encoding="utf-8")
                    if "01_first.wav" in txt and "02_second.wav" in txt:
                        got_forward = True
                        break
                time.sleep(0.02)
            assert got_forward, (
                f"owner did not process forwarded paths: "
                f"{state_ini.read_text() if state_ini.exists() else 'missing'}"
            )
            txt = state_ini.read_text(encoding="utf-8")
            assert "\nplay\t2\t0\t" in txt and "01_first.wav" in txt, (
                f"forwarded paths did not start playback:\n{txt}"
            )
            assert "pl\t" in txt and "02_second.wav" in txt, (
                f"forwarded paths missing from playlist:\n{txt}"
            )
            activate = subprocess.run(
                [str(standalone_bin), "--headless", "--single-instance", "--frames", "2"],
                cwd=ROOT, env=env_handoff, capture_output=True, text=True, timeout=5,
            )
            assert activate.returncode == 0, (
                f"activate-only handoff failed: rc={activate.returncode} stderr={activate.stderr}"
            )
            assert owner.poll() is None, "activate-only sender must not replace the live owner"
        finally:
            owner.terminate()
            try:
                owner.wait(timeout=3)
            except subprocess.TimeoutExpired:
                owner.kill()
                owner.wait()

        # A SIGKILLed owner leaves a stale socket; the next launch must reclaim it cleanly.
        owner2 = subprocess.Popen(
            [str(standalone_bin), "--headless", "--single-instance", "--dir", str(handoff_music)],
            cwd=ROOT, env=env_handoff, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            for _ in range(100):
                if sock_path.exists() or owner2.poll() is not None:
                    break
                time.sleep(0.02)
            assert owner2.poll() is None and sock_path.exists(), "stale-recovery owner failed to start"
            owner2.kill()
            owner2.wait(timeout=3)
        finally:
            if owner2.poll() is None:
                owner2.kill()
                owner2.wait()
        assert sock_path.exists(), "SIGKILL should leave a stale socket for reclaim coverage"
        reclaim = subprocess.run(
            [str(standalone_bin), "--headless", "--single-instance", "--frames", "2",
             "--dir", str(handoff_music)],
            cwd=ROOT, env=env_handoff, capture_output=True, text=True, timeout=5,
        )
        assert reclaim.returncode == 0, (
            f"stale socket reclaim failed: rc={reclaim.returncode} stderr={reclaim.stderr}"
        )
        assert not sock_path.exists(), "owner cleanup should remove its instance socket"
        print("[13/13] Standalone export binary (--dir, --frames, positional folder, handoff): PASS")
    else:
        print("[13/13] Standalone export binary not built yet (skipped in fast test): SKIP")



def shard_tags(root_tmp: Path):
    env = make_isolated_env(root_tmp, 'tags_base')
    tag_dir = root_tmp / "tagged_music"
    tag_state = root_tmp / "tagged_state"
    tag_dir.mkdir(parents=True, exist_ok=True)
    tag_state.mkdir(parents=True, exist_ok=True)

    # 1) MP3 ID3v2.3 + numeric genre (17)=Rock + TXXX mood + TCOM composer
    write_tagged_mp3(tag_dir / "t1_starlight.mp3", 3, [
        id3v23_frame("TPE1", b"\x03Alice Composer"),
        id3v23_frame("TALB", b"\x03Midnight Echoes"),
        id3v23_frame("TIT2", b"\x03Starlight"),
        id3v23_frame("TCON", b"\x00(17)"),
        id3v23_frame("TYER", b"\x002023"),
        id3v23_frame("TCOM", b"\x03Johann Bach"),
        id3v23_frame("TXXX", b"\x03mood\x00Chill"),
    ])
    # 2) MP3 ID3v2.4 UTF-8 + TDRC + TXXX mood
    write_tagged_mp3(tag_dir / "t2_sunrise.mp3", 4, [
        id3v24_frame("TPE1", b"\x03Bob Artist"),
        id3v24_frame("TALB", b"\x03Dawn"),
        id3v24_frame("TIT2", b"\x03Sunrise"),
        id3v24_frame("TCON", b"\x03Ambient"),
        id3v24_frame("TDRC", b"\x032021-06-15"),
        id3v24_frame("TXXX", b"\x03mood\x00Focus"),
    ])
    # 3) FLAC Vorbis Comment with CJK Artist + custom MOOD & LABEL
    write_tagged_flac(tag_dir / "t3_sakamoto.flac", [
        "ARTIST=坂本龍一",
        "ALBUM=Thousand Knives",
        "TITLE=Merry",
        "GENRE=Electronic",
        "DATE=1978",
        "MOOD=Chill",
        "LABEL=Alfa",
    ])
    # 4) WAV with trailing LIST/INFO
    write_tagged_wav(tag_dir / "t4_warm.wav", 3.0, [
        ("IART", "Charlie Wave"),
        ("IPRD", "Studio Sessions"),
        ("INAM", "Warm Tape"),
        ("IGNR", "Jazz"),
        ("ICRD", "2019"),
        ("ICMT", "Recorded live"),
    ])
    # 5) Untagged WAV (must sink to bottom when sorting by tags)
    write_wav(tag_dir / "t5_untagged.wav", 3.0, 330.0)

    env_tag = dict(env)
    env_tag["MUSICPLAYER_DIR"] = str(tag_dir)
    env_tag["XDG_STATE_HOME"] = str(tag_state)

    st1 = FastCSession(env_tag)
    try:
        st1.wait_scan(5)
        # Wait for Phase 2 probe to finish so meta.tsv v2 is written
        for _ in range(40):
            st1.step(2)
            if (tag_state / "musicplayer" / "meta.tsv").exists():
                break
            time.sleep(0.02)
        meta_txt = (tag_state / "musicplayer" / "meta.tsv").read_text(encoding="utf-8")
        assert meta_txt.startswith("# FastC MediaMeta v2\t"), f"expected v2 cache header: {meta_txt[:80]}"
        assert "Alice Composer" in meta_txt and "坂本龍一" in meta_txt and "Charlie Wave" in meta_txt
        assert "mood=Chill" in meta_txt and "composer=Johann Bach" in meta_txt

        # Default profile is Minimal: only Name column shown, profile dropdown lives inside right-click column menu
        w = st1.widgets()
        assert "mp_sort_tag_name" in w and "mp_sort_artist" not in w and "mp_sort_len" not in w, (
            f"Minimal profile must show only Name column: {list(w.keys())}"
        )
        assert "mp_col_profile_dd" not in w, "Column Profile dropdown should be inside right-click menu, not main banner"
        assert "issues=0" in st1.cmd("audit layout"), f"Default tag layout audit failed"

        def set_filter(q: str):
            st1.cmd("input click-widget mp_filter")
            st1.step(1)
            st1.ctrl_key("a")
            st1.cmd("input key backspace")
            st1.step(1)
            if q:
                st1.cmd(f"input text {q}")
            st1.step(3)
            st1.cmd("input key esc")
            st1.step(2)

        # Plain & prefixed tag filtering (author:/artist:/a:, album:"...", genre:, year range, custom key:, -neg, missing:)
        set_filter("author:alice")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"author:alice failed: {st1.texts()[:6]}"
        assert st1.widgets()["ln_0"]["label"] == "Starlight"

        set_filter("genre:rock")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"genre:rock (ID3v1 (17)) failed: {st1.texts()[:6]}"

        set_filter("year:2020-2024")
        assert any("Music (2 / 5" in t for t in st1.texts()), f"year:2020-2024 failed: {st1.texts()[:6]}"

        set_filter("mood:chill")
        assert any("Music (2 / 5" in t for t in st1.texts()), f"custom mood:chill failed: {st1.texts()[:6]}"

        set_filter("坂本龍一")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"plain CJK artist search failed: {st1.texts()[:6]}"

        set_filter("missing:artist")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"missing:artist failed: {st1.texts()[:6]}"
        assert st1.widgets()["ln_0"]["label"] == "t5_untagged.wav"

        set_filter("-artist:bob mood:chill")
        assert any("Music (2 / 5" in t for t in st1.texts()), f"combined -artist:bob mood:chill failed: {st1.texts()[:6]}"

        # Fuzzy finding in Library Track Filter (unquoted free-text & tag values)
        set_filter("strl")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"fuzzy 'strl' did not match Starlight: {st1.texts()[:8]}"
        assert st1.widgets()["ln_0"]["label"] == "Starlight"
        set_filter("author:alc")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"fuzzy 'author:alc' did not match Alice: {st1.texts()[:8]}"
        set_filter("skmt")
        assert any("Music (1 / 5" in t for t in st1.texts()), f"fuzzy 'skmt' did not match sakamoto: {st1.texts()[:8]}"

        set_filter("")
        assert any("Music (5 ·" in t for t in st1.texts()), f"filter clear failed: {st1.texts()[:6]}"

        # Live-preview Column Profile dropdown inside right-click column menu: hover Artist previews live, Esc reverts!
        hdr0 = st1.widgets()["mp_sort_tag_name"]
        st1.cmd(f"input rclick {hdr0['cx']} {hdr0['cy']}")
        st1.step(2)
        assert "mp_col_profile_dd" in st1.widgets(), f"Column Profile dropdown missing at top of right-click menu: {list(st1.widgets().keys())}"
        st1.cmd("input click-widget mp_col_profile_dd")
        st1.step(2)
        w_dd = st1.widgets()
        assert "mp_col_profile_dd:Artist" in w_dd, f"profile dropdown options missing: {list(w_dd.keys())}"
        art_opt = w_dd["mp_col_profile_dd:Artist"]
        st1.cmd(f"input move {art_opt['cx']} {art_opt['cy']}")
        st1.step(2)
        assert "mp_sort_artist" in st1.widgets(), "hovering Artist profile did not live-preview Artist column"
        st1.cmd("input key esc")
        st1.step(2)
        st1.cmd("input key esc")
        st1.step(2)
        assert "mp_sort_artist" not in st1.widgets(), "Esc did not revert live-previewed Artist profile"

        # Command Palette: switch to Full Tags profile via real inline Column Profile dropdown!
        st1.ctrl_key("p")
        st1.cmd("input text Full Tags")
        st1.step(2)
        assert "mp_m_pal__dd1009" in st1.widgets(), f"Column Profile dropdown missing in palette: {list(st1.widgets().keys())}"
        st1.cmd("input click-widget mp_m_pal__dd1009")
        st1.step(2)
        st1.cmd("input click-widget mp_m_pal__dd1009:Full Tags")
        st1.step(2)
        st1.cmd("input key esc")
        st1.step(2)
        w_full = st1.widgets()
        for ck in ("mp_sort_filename", "mp_sort_tag_name", "mp_sort_title", "mp_sort_artist", "mp_sort_album", "mp_sort_genre", "mp_sort_year", "mp_sort_len"):
            assert ck in w_full, f"Full Tags profile missing {ck}: {list(w_full.keys())}"
        assert "issues=0" in st1.cmd("audit layout"), f"Full Tags layout audit failed: {st1.cmd('audit layout')}"

        # Sort by Artist asc & desc: untagged track MUST stay at bottom in BOTH directions!
        st1.cmd("input click-widget mp_sort_artist")
        st1.step(2)
        w_asc = st1.widgets()
        assert w_asc["ln_0"]["label"] == "t1_starlight.mp3", f"Artist asc first wrong: {w_asc['ln_0']}"
        assert w_asc["ln_4"]["label"] == "t5_untagged.wav", f"Untagged must be last on Artist asc: {w_asc['ln_4']}"
        st1.cmd("input click-widget mp_sort_artist")
        st1.step(2)
        w_desc = st1.widgets()
        assert w_desc["ln_4"]["label"] == "t5_untagged.wav", f"Untagged must stay last on Artist desc: {w_desc['ln_4']}"

        # Right-click column header -> enable custom tag column ('mood' is top frequency key -> mp_cm_x_0)
        hdr_n = w_desc["mp_sort_filename"]
        st1.cmd(f"input rclick {hdr_n['cx']} {hdr_n['cy']}")
        st1.step(2)
        w_cm = st1.widgets()
        assert "mp_cm_filename" in w_cm and "mp_cm_tag_name" in w_cm, f"Filename/Name checkboxes missing: {list(w_cm.keys())}"
        assert "mp_cm_x_0" in w_cm, f"Custom tag checkbox missing in right-click column menu: {list(w_cm.keys())}"
        st1.cmd("input click-widget mp_cm_x_0")
        st1.step(2)
        st1.cmd("input key esc")
        st1.step(2)
        w_cust = st1.widgets()
        assert "mp_sort_custom" in w_cust, f"Custom tag column did not appear: {list(w_cust.keys())}"
        assert "Mood" in w_cust["mp_sort_custom"]["label"], f"Expected Mood custom header: {w_cust['mp_sort_custom']}"
        assert "issues=0" in st1.cmd("audit layout"), f"Custom tag column layout audit failed: {st1.cmd('audit layout')}"

        # Switch to Artist profile via right-click column menu dropdown:
        # verify tagged tracks show Title tag and untagged track falls back to filename cleanly!
        hdr_c = st1.widgets()["mp_sort_filename"]
        st1.cmd(f"input rclick {hdr_c['cx']} {hdr_c['cy']}")
        st1.step(2)
        st1.cmd("input click-widget mp_col_profile_dd")
        st1.step(2)
        st1.cmd("input click-widget mp_col_profile_dd:Artist")
        st1.step(2)
        st1.cmd("input key esc")
        st1.step(2)
        w_art = st1.widgets()
        assert "mp_sort_tag_name" in w_art and "mp_sort_filename" not in w_art, (
            f"Artist profile should show tag-based Name and hide Filename: {list(w_art.keys())}"
        )
        st1.cmd("input click-widget mp_sort_tag_name")
        st1.step(2)
        w_tn = st1.widgets()
        tn_labels = [w_tn[f"ln_{i}"]["label"] for i in range(5)]
        assert "Starlight" in tn_labels and "t5_untagged.wav" in tn_labels, (
            f"Tag-based Name column must show Title tags and fallback to Filename: {tn_labels}"
        )
        hdr_n2 = w_tn["mp_sort_tag_name"]
        st1.cmd(f"input rclick {hdr_n2['cx']} {hdr_n2['cy']}")
        st1.step(2)
        st1.cmd("input click-widget mp_cm_x_0")
        st1.step(2)
        st1.cmd("input key esc")
        st1.step(2)
        w_pre = st1.widgets()
        art_w_before = w_pre["mp_sort_artist"]["w"]
        adiv_x = w_pre["mp_sort_artist"]["x"] - 3
        adiv_y = w_pre["mp_sort_artist"]["cy"]
        st1.cmd(f"input mousedown {adiv_x} {adiv_y}")
        st1.step(1)
        st1.cmd(f"input move {adiv_x - 36} {adiv_y}")
        st1.step(1)
        st1.cmd(f"input mouseup {adiv_x - 36} {adiv_y}")
        st1.step(3)
        art_w_resized = st1.widgets()["mp_sort_artist"]["w"]
        assert art_w_resized > art_w_before + 25, f"Artist column drag failed: {art_w_before} -> {art_w_resized}"

        # Add first track to Playlist and verify Playlist remains plain (Track | Length only)
        st1.cmd("input click-widget lg_0")
        st1.step(2)
        w_pl = st1.widgets()
        assert "pn_0" in w_pl and "pl_0" in w_pl, "Playlist track row missing"
    finally:
        st1.close()

    # Verify restart persistence of ALL column settings (col_mask, custom_col_key, resized Artist width) + warm cache tags!
    st2 = FastCSession(env_tag)
    try:
        st2.wait_scan(5)
        st2.step(3)
        w_re = st2.widgets()
        assert "mp_sort_artist" in w_re, f"Artist column did not persist across restart: {list(w_re.keys())}"
        assert "mp_sort_custom" in w_re and "Mood" in w_re["mp_sort_custom"]["label"], (
            f"Custom Mood column did not persist across restart: {w_re.get('mp_sort_custom')}"
        )
        assert abs(w_re["mp_sort_artist"]["w"] - art_w_resized) <= 2, (
            f"Resized Artist width did not persist across restart: {w_re['mp_sort_artist']['w']} vs {art_w_resized}"
        )
        assert "issues=0" in st2.cmd("audit layout"), f"Restarted tag layout audit failed"
        print("[14/14] Audio tags (MP3/FLAC/WAV + custom), filtering, sorting, live profiles & restart persistence: PASS")

        # 15a. Song-click Undo/Redo + Normalize Undo/Redo + Clear Filter Undo/Redo + Font Dropdown Pinning
        # Pick the two 3s WAV tracks (avoiding header-only 0-frame FLAC/short MP3 stubs that hit EOF immediately).
        wav_rows = [k for k, v in sorted(w_re.items())
                    if k.startswith("ln_") and ("Warm Tape" in v["label"] or "t5_untagged" in v["label"])]
        assert len(wav_rows) == 2, f"Expected two WAV rows for undo/redo test: {w_re}"
        st2.cmd(f"input click-widget {wav_rows[0]}")
        st2.step(3)
        tb_a = st2.state()["title_buf"]
        assert tb_a != '"Music Player"', f"Song A did not play: {tb_a}"
        st2.cmd(f"input click-widget {wav_rows[1]}")
        st2.step(3)
        tb_b = st2.state()["title_buf"]
        assert tb_b != tb_a and tb_b != '"Music Player"', f"Song B did not play: {tb_b} vs {tb_a}"
        st2.ctrl_key("z")
        for _ in range(40):
            st2.step(2)
            if st2.state()["title_buf"] == tb_a:
                break
            time.sleep(0.01)
        assert st2.state()["title_buf"] == tb_a, f"Ctrl+Z did not return to Song A: {st2.state()['title_buf']} vs {tb_a}"
        st2.ctrl_key("y")
        for _ in range(40):
            st2.step(2)
            if st2.state()["title_buf"] == tb_b:
                break
            time.sleep(0.01)
        assert st2.state()["title_buf"] == tb_b, f"Ctrl+Y did not redo back to Song B: {st2.state()['title_buf']} vs {tb_b}"

        # Normalize toggle undo/redo (inside Options modal)
        norm0 = int(st2.state()["normalize"])
        st2.cmd("input click-widget mp_options_btn")
        st2.step(2)
        st2.cmd("input click-widget mp_norm")
        st2.step(2)
        assert int(st2.state()["normalize"]) == (1 - norm0), "Normalize checkbox did not toggle"
        st2.ctrl_key("z")
        st2.step(2)
        assert int(st2.state()["normalize"]) == norm0, "Ctrl+Z did not undo Normalize"
        st2.ctrl_key("y")
        st2.step(2)
        assert int(st2.state()["normalize"]) == (1 - norm0), "Ctrl+Y did not redo Normalize"
        st2.cmd("input key esc")
        st2.step(2)

        # Clear Filter button undo/redo
        st2.cmd("input click-widget mp_filter")
        st2.step(1)
        st2.cmd("input text alice")
        st2.step(3)
        st2.cmd("input key esc")
        st2.step(2)
        assert "mp_flt_clr" in st2.widgets(), "Clear Filter button missing"
        st2.cmd("input click-widget mp_flt_clr")
        st2.step(2)
        assert st2.state()["filter_buf"].strip('"') == "", f"Clear Filter did not clear filter_buf: {st2.state()['filter_buf']}"
        st2.ctrl_key("z")
        st2.step(2)
        assert "alice" in st2.state()["filter_buf"], f"Ctrl+Z did not restore cleared filter: {st2.state()['filter_buf']}"
        st2.ctrl_key("y")
        st2.step(2)
        assert st2.state()["filter_buf"].strip('"') == "", f"Ctrl+Y did not redo Clear Filter: {st2.state()['filter_buf']}"

        # Dropdown trigger & popup pinning during live font-size reflow (inside Options modal)
        st2.cmd("input click-widget mp_options_btn")
        st2.step(2)
        st2.cmd("input click-widget mp_font_dd")
        st2.step(2)
        w_dd0 = st2.widgets()
        trig0 = (w_dd0["mp_font_dd"]["x"], w_dd0["mp_font_dd"]["y"], w_dd0["mp_font_dd"]["w"], w_dd0["mp_font_dd"]["h"])
        opt22_0 = (w_dd0["mp_font_dd:22 px"]["x"], w_dd0["mp_font_dd:22 px"]["y"], w_dd0["mp_font_dd:22 px"]["w"], w_dd0["mp_font_dd:22 px"]["h"])
        st2.cmd(f"input move {w_dd0['mp_font_dd:22 px']['cx']} {w_dd0['mp_font_dd:22 px']['cy']}")
        st2.step(3)
        w_dd1 = st2.widgets()
        trig1 = (w_dd1["mp_font_dd"]["x"], w_dd1["mp_font_dd"]["y"], w_dd1["mp_font_dd"]["w"], w_dd1["mp_font_dd"]["h"])
        opt22_1 = (w_dd1["mp_font_dd:22 px"]["x"], w_dd1["mp_font_dd:22 px"]["y"], w_dd1["mp_font_dd:22 px"]["w"], w_dd1["mp_font_dd:22 px"]["h"])
        assert trig1 == trig0, f"Open dropdown trigger moved during live font reflow: {trig0} -> {trig1}"
        assert opt22_1 == opt22_0, f"Open dropdown popup moved during live font reflow: {opt22_0} -> {opt22_1}"
        assert "issues=0" in st2.cmd("audit layout"), "Pinned dropdown layout audit failed"
        st2.cmd("input key esc")
        st2.step(2)
        assert w_dd0["mp_font_dd"]["label"] == st2.widgets()["mp_font_dd"]["label"], "Esc did not revert font preview"
        st2.cmd("input key esc")
        st2.step(2)

        # Hide ALL visible columns (Name, Artist, Length, Date, Mood) -> col_mask == 0!
        hdr_all = st2.widgets()["mp_sort_tag_name"]
        st2.cmd(f"input rclick {hdr_all['cx']} {hdr_all['cy']}")
        st2.step(2)
        for cbk in ("mp_cm_tag_name", "mp_cm_artist", "mp_cm_len", "mp_cm_date", "mp_cm_x_0"):
            st2.cmd(f"input click-widget {cbk}")
            st2.step(1)
        st2.cmd("input key esc")
        st2.step(2)
        w_zero = st2.widgets()
        assert "mp_sort_empty" in w_zero, f"Hiding all columns should show recovery header: {list(w_zero.keys())}"
        assert "ln_0" not in w_zero and "lg_0" not in w_zero, (
            f"Songs/gutter must NOT be clickable when all columns are hidden: {list(w_zero.keys())}"
        )
        assert st2.state()["col_mask"] == "0", f"Expected col_mask=0 when all columns hidden: {st2.state()['col_mask']}"
        assert "issues=0" in st2.cmd("audit layout"), f"All-hidden columns audit failed: {st2.cmd('audit layout')}"
    finally:
        st2.close()

    # Restart with ALL columns hidden: col_mask=0 must persist (never snap back), list acts empty, and click restores menu!
    st3 = FastCSession(env_tag)
    try:
        st3.wait_scan(5)
        st3.step(2)
        w_st3 = st3.widgets()
        assert st3.state()["col_mask"] == "0", f"col_mask=0 did not persist across restart: {st3.state()['col_mask']}"
        assert "mp_sort_empty" in w_st3, "Recovery header missing after restart with all columns hidden"
        assert "ln_0" not in w_st3 and "lg_0" not in w_st3, (
            f"Hidden-columns list must have zero clickable song/gutter rows after restart: {list(w_st3.keys())}"
        )
        # Clicking inside the hidden library list area must NOT start playing any song
        prev_title = st3.state()["title_buf"]
        st3.cmd("input click 200 180")
        st3.step(3)
        assert st3.state()["title_buf"] == prev_title, (
            f"Clicking empty hidden-columns list should not play a track: {st3.state()['title_buf']!r}"
        )
        assert "issues=0" in st3.cmd("audit layout"), f"Hidden-columns restart audit failed: {st3.cmd('audit layout')}"
        st3.cmd("input click-widget mp_sort_empty")
        st3.step(2)
        assert "mp_cm_filename" in st3.widgets(), "Clicking empty header did not reopen column menu"
        st3.cmd("input click-widget mp_cm_filename")
        st3.step(2)
        st3.cmd("input key esc")
        st3.step(2)
        assert "mp_sort_filename" in st3.widgets(), "Restoring Filename column from empty state failed"
        assert "ln_0" in st3.widgets(), "Restoring Filename column did not restore clickable track rows"
    finally:
        st3.close()


    # 18. Live refresh of changed tags (auto-detect via verify-media + force-rescan when mtime/size preserved)
    tr_dir = root_tmp / "tag_refresh_music"
    tr_state = root_tmp / "tag_refresh_state"
    tr_dir.mkdir(parents=True, exist_ok=True)
    tr_state.mkdir(parents=True, exist_ok=True)
    tr_wav = tr_dir / "track_edit.wav"
    write_tagged_wav(tr_wav, 2.0, [("IART", "Old Artist"), ("IPRD", "Old Album")])

    env_tr = dict(env)
    env_tr["MUSICPLAYER_DIR"] = str(tr_dir)
    env_tr["XDG_STATE_HOME"] = str(tr_state)
    str1 = FastCSession(env_tr)
    try:
        str1.wait_scan(1)
        # Switch to Album profile via right-click column menu so Artist/Album columns are visible
        hdr_tr = str1.widgets()["mp_sort_tag_name"]
        str1.cmd(f"input rclick {hdr_tr['cx']} {hdr_tr['cy']}")
        str1.step(2)
        str1.cmd("input click-widget mp_col_profile_dd")
        str1.step(2)
        str1.cmd("input click-widget mp_col_profile_dd:Album")
        str1.step(2)
        str1.cmd("input key esc")
        str1.step(3)
        assert any("Old Artist" in t for t in str1.texts()), f"initial tag missing: {str1.texts()[:25]}"

        # Edit tags on disk (changed size/mtime) -> automatic verify-media refreshes live & updates meta.tsv!
        write_tagged_wav(tr_wav, 2.0, [("IART", "Fresh Composer"), ("IPRD", "New Edition")])
        st_fresh = tr_wav.stat()
        os.utime(tr_wav, ns=(st_fresh.st_atime_ns, st_fresh.st_mtime_ns + 2_000_000_000))
        assert "verify_submitted=1" in str1.cmd("input verify-media")
        refreshed = False
        for _ in range(30):
            str1.step(2)
            tx = str1.texts()
            if any("Fresh Composer" in t for t in tx) and any("New Edition" in t for t in tx):
                refreshed = True
                break
            time.sleep(0.02)
        assert refreshed, f"live tag edit was not refreshed on verify-media: {str1.texts()[:25]}"
        assert not any("Old Artist" in t for t in str1.texts()), "stale Old Artist tag remained after refresh"

        # Same-size + preserved-mtime tag edit -> explicit Rescan Music Folder bypasses cache & refreshes!
        st_before_same = tr_wav.stat()
        write_tagged_wav(tr_wav, 2.0, [("IART", "SameSizeArtist"), ("IPRD", "SameSizeAlb")])
        os.utime(tr_wav, ns=(st_before_same.st_atime_ns, st_before_same.st_mtime_ns))
        assert tr_wav.stat().st_size == st_before_same.st_size, "expected identical byte size for padding-edit test"
        str1.ctrl_key("p")
        str1.step(2)
        str1.cmd("input text Rescan Music Folder")
        str1.step(2)
        str1.cmd("input key enter")
        refreshed_force = False
        for _ in range(30):
            str1.step(2)
            if any("SameSizeArtist" in t for t in str1.texts()):
                refreshed_force = True
                break
            time.sleep(0.02)
        assert refreshed_force, f"explicit Rescan failed to refresh same-size/same-mtime tag edit: {str1.texts()[:25]}"
    finally:
        str1.close()

    # Verify meta.tsv was updated so restarting immediately displays the refreshed tags!
    str2 = FastCSession(env_tr)
    try:
        str2.wait_scan(1)
        str2.step(3)
        assert any("SameSizeArtist" in t for t in str2.texts()), f"refreshed tag not persisted in meta.tsv across restart: {str2.texts()[:25]}"

        # 18b. Live file rename + simultaneous tag-edit+rename + subfolder rename + Undo/Redo integrity!
        sub_dir = tr_dir / "album_sub"
        sub_dir.mkdir(parents=True, exist_ok=True)
        sub_a = sub_dir / "sub_alpha.wav"
        write_tagged_wav(sub_a, 1.5, [("IART", "SubArtist"), ("IPRD", "SubAlbum")])
        str2.cmd("input verify-media")
        for _ in range(30):
            str2.step(2)
            if any("sub_alpha.wav" in t or "SubArtist" in t for t in str2.texts()):
                break
            time.sleep(0.02)

        # Play track_edit.wav, add it to Playlist, and set a Crop (3 undo steps!)
        str2.cmd("input click-widget mp_sort_tag_name")
        str2.step(2)
        # Switch to Minimal+Artist or keep Album profile; find row for track_edit.wav
        w_tr = str2.widgets()
        tr_row = None
        for rk, rv in w_tr.items():
            if rk.startswith("ln_") and "track_edit.wav" in rv["label"]:
                tr_row = rk.split("_")[1]
                break
        assert tr_row is not None, f"track_edit.wav row not found: {w_tr}"
        str2.cmd(f"input click-widget ln_{tr_row}")
        str2.step(4)
        assert "track_edit.wav" in str2.state()["title_buf"], f"Active title wrong: {str2.state()['title_buf']}"
        str2.cmd(f"input click-widget lg_{tr_row}")
        str2.step(3)
        assert any("Playlist (1" in t for t in str2.texts()), f"Track not queued in Playlist: {str2.texts()[:25]}"
        # Advance playhead slightly and press 'i' to record a manual Crop in undo history
        str2.cmd("input key right")
        str2.step(2)
        str2.cmd("input key i")
        str2.step(3)

        # (A) Pure rename of active playing track -> Library, Playlist, and Window Title ALL refresh live!
        tr_renamed = tr_dir / "renamed_song.wav"
        tr_wav.rename(tr_renamed)
        assert "verify_submitted=1" in str2.cmd("input verify-media")
        got_ren = False
        for _ in range(40):
            str2.step(2)
            if "renamed_song.wav" in str2.state()["title_buf"]:
                got_ren = True
                break
            time.sleep(0.02)
        assert got_ren, f"Active track window title did not refresh on rename: {str2.state()['title_buf']}"
        tx_ren = " | ".join(str2.texts())
        assert "renamed_song.wav" in tx_ren and "track_edit.wav" not in tx_ren and "missing" not in tx_ren.lower(), (
            f"Rename left stale name or missing flag: {tx_ren}"
        )

        # (B) Simultaneous atomic tag-edit + rename (new file + unlink old -> hash, size, inode, name ALL change!)
        tr_retagged = tr_dir / "mp3tag_renamed.wav"
        write_tagged_wav(tr_retagged, 2.0, [("IART", "Renamed Maestro"), ("IPRD", "Final Edition")])
        tr_renamed.unlink()
        assert "verify_submitted=1" in str2.cmd("input verify-media")
        got_retag = False
        for _ in range(40):
            str2.step(2)
            tx_cur = " | ".join(str2.texts())
            if "mp3tag_renamed.wav" in str2.state()["title_buf"] and "Renamed Maestro" in tx_cur:
                got_retag = True
                break
            time.sleep(0.02)
        assert got_retag, f"Simultaneous tag-edit+rename did not heal & refresh live: title={str2.state()['title_buf']} tx={str2.texts()[:25]}"
        tx_rt = " | ".join(str2.texts())
        assert "Final Edition" in tx_rt and "missing" not in tx_rt.lower(), (
            f"Simultaneous tag-edit+rename left missing flag or stale tags: {tx_rt}"
        )

        # (C) Subfolder rename + new file added inside subfolder -> detected live via subdirs_mtime_sig!
        sub_b = sub_dir / "sub_beta.wav"
        sub_a.rename(sub_b)
        st_sub = sub_dir.stat()
        os.utime(sub_dir, ns=(st_sub.st_atime_ns, st_sub.st_mtime_ns + 2_000_000_000))
        assert "verify_submitted=1" in str2.cmd("input verify-media")
        got_sub = False
        for _ in range(40):
            str2.step(2)
            tx_sub = " | ".join(str2.texts())
            if "sub_beta.wav" in tx_sub and "sub_alpha.wav" not in tx_sub and "missing" not in tx_sub.lower():
                got_sub = True
                break
            time.sleep(0.02)
        assert got_sub, f"Subfolder rename did not refresh live: {str2.texts()[:25]}"

        # (D) Undo / Redo integrity after live rename + tag edit:
        # Undo Crop -> Undo Seek -> Undo Playlist add -> Redo Playlist add -> Redo Seek -> Redo Crop;
        # every step must stay cleanly bound to mp3tag_renamed.wav with zero missing rows!
        str2.ctrl_key("z")  # undo Crop
        str2.step(3)
        str2.ctrl_key("z")  # undo Seek (+5s)
        str2.step(3)
        str2.ctrl_key("z")  # undo Playlist add
        str2.step(3)
        assert any("Playlist (0" in t for t in str2.texts()), f"Ctrl+Z after rename failed to undo playlist add: {str2.texts()[:25]}"
        str2.ctrl_key("y")  # redo Playlist add -> must restore mp3tag_renamed.wav (NOT dead track_edit.wav!)
        str2.step(3)
        tx_redo = " | ".join(str2.texts())
        assert "Playlist (1" in tx_redo and "mp3tag_renamed.wav" in tx_redo and "missing" not in tx_redo.lower(), (
            f"Ctrl+Y after rename restored stale/missing entry: {tx_redo}"
        )
        str2.ctrl_key("y")  # redo Seek
        str2.step(3)
        str2.ctrl_key("y")  # redo Crop
        str2.step(3)
        assert "mp3tag_renamed.wav" in str2.state()["title_buf"], (
            f"Ctrl+Y corrupted active track after rename: {str2.state()['title_buf']}"
        )
        assert "issues=0" in str2.cmd("audit layout"), f"Layout audit failed after rename+undo/redo: {str2.cmd('audit layout')}"
        print("[18/18] Live tag refresh, live rename, atomic re-tag+rename, subfolder rename & Undo/Redo sync: PASS")
    finally:
        str2.close()


    # 15b. Additional formats: MIDI (.mid), Opus (.opus & .oga), M4A (.m4a), MP4 audio (.mp4), WebM audio (.webm)
    fmt_dir = root_tmp / "extra_formats"
    fmt_state = root_tmp / "extra_state"
    fmt_dir.mkdir(parents=True, exist_ok=True)
    fmt_state.mkdir(parents=True, exist_ok=True)

    # 2) Ogg Opus (.opus and .oga) with OpusHead + OpusTags (optionally >20 Ogg pages cover art) + valid CELT packets
    def write_test_ogg_opus(path: Path, artist: str, mood: str, samples_48k: int = 96000, big_art_bytes: int = 0):
        def ogg_page(payload: bytes, granule: int, seq: int, header_type: int, serial: int = 0x12345678, terminate: bool = True) -> bytes:
            segs = []
            rem = len(payload)
            while rem >= 255:
                segs.append(255)
                rem -= 255
            if terminate or rem > 0:
                segs.append(rem)
            return struct.pack("<4sBBqIIIB", b"OggS", 0, header_type, granule, serial, seq, 0, len(segs)) + bytes(segs) + payload
        head = b"OpusHead" + struct.pack("<BBHIhB", 1, 2, 312, 48000, 0, 0)
        tags = bytearray(b"OpusTags")
        vend = b"fastc"
        tags += struct.pack("<I", len(vend)) + vend
        clist = [f"ARTIST={artist}".encode("utf-8"), f"MOOD={mood}".encode("utf-8")]
        if big_art_bytes > 0:
            clist.append(b"METADATA_BLOCK_PICTURE=" + (b"A" * big_art_bytes))
        tags += struct.pack("<I", len(clist))
        for cb in clist:
            tags += struct.pack("<I", len(cb)) + cb
        pages = [ogg_page(head, 0, 0, 0x02)]
        off = 0
        pno = 1
        while off < len(tags):
            chunk = bytes(tags[off:off + 4080])
            cont = 0x01 if off > 0 else 0x00
            off += len(chunk)
            pages.append(ogg_page(chunk, 0, pno, cont, terminate=(off >= len(tags))))
            pno += 1
        # Real valid 20ms stereo CELT Opus packet (960 samples @ 48 kHz)
        pkt = bytes([0xFC, 0x88, 0x42, 0x11, 0x22, 0x33, 0x44, 0x55])
        n_pkts = max(10, samples_48k // 960)
        gran = 0
        idx = 0
        while idx < n_pkts:
            batch = min(10, n_pkts - idx)
            idx += batch
            gran += batch * 960
            fl = 0x04 if idx >= n_pkts else 0x00
            segs = [len(pkt)] * batch
            pages.append(
                struct.pack("<4sBBqIIIB", b"OggS", 0, fl, gran + 312, 0x12345678, pno, 0, len(segs))
                + bytes(segs) + (pkt * batch)
            )
            pno += 1
        path.write_bytes(b"".join(pages))

    # 3) MP4 / M4A container with skipped video track + audio track + iTunes tags
    def write_test_mp4(path: Path, artist: str, title: str, include_video: bool):
        def box(btype: bytes, body: bytes) -> bytes:
            return struct.pack(">I4s", 8 + len(body), btype) + body
        def itunes_str(atom: bytes, val: str) -> bytes:
            vb = val.encode("utf-8")
            return box(atom, box(b"data", struct.pack(">II", 1, 0) + vb))
        ftyp = box(b"ftyp", b"M4A \x00\x00\x00\x00M4A isom")
        mvhd = box(b"mvhd", struct.pack(">IIIIII", 0, 0, 0, 1000, 3000, 0x00010000) + (b"\x00" * 76))
        traks = bytearray()
        if include_video:
            vhdlr = box(b"hdlr", struct.pack(">II4s", 0, 0, b"vide") + (b"\x00" * 13))
            vmdhd = box(b"mdhd", struct.pack(">IIIIII", 0, 0, 0, 90000, 270000, 0))
            traks += box(b"trak", box(b"mdia", vmdhd + vhdlr))
        shdlr = box(b"hdlr", struct.pack(">II4s", 0, 0, b"soun") + (b"\x00" * 13))
        smdhd = box(b"mdhd", struct.pack(">IIIIII", 0, 0, 0, 48000, 144000, 0))
        mp4a_entry = (b"\x00" * 6) + struct.pack(">H", 1) + (b"\x00" * 8) + struct.pack(">HHII", 2, 16, 0, 48000 << 16)
        stsd = box(b"stsd", struct.pack(">II", 0, 1) + box(b"mp4a", mp4a_entry))
        stbl = box(b"stbl", stsd)
        traks += box(b"trak", box(b"mdia", smdhd + shdlr + box(b"minf", stbl)))
        ilst = box(b"ilst", itunes_str(b"\xa9ART", artist) + itunes_str(b"\xa9nam", title))
        meta = box(b"meta", struct.pack(">I", 0) + ilst)
        udta = box(b"udta", meta)
        moov = box(b"moov", mvhd + bytes(traks) + udta)
        mdat = box(b"mdat", b"\x00" * 64)
        path.write_bytes(ftyp + mdat + moov)

    # 4) WebM/Matroska with V_VP9 video track (incl. >64 KiB video frame + video-only Cues) + A_PCM/INT/LIT audio + Tags
    def write_test_webm(path: Path, artist: str, title: str, include_duration: bool = True):
        def vint_sz(n: int) -> bytes:
            if n < 0x7F:
                return bytes([0x80 | n])
            if n < 0x3FFF:
                return struct.pack(">H", 0x4000 | n)
            return struct.pack(">I", 0x10000000 | n)
        def elem(eid: bytes, body: bytes) -> bytes:
            return eid + vint_sz(len(body)) + body
        ebml = elem(b"\x1A\x45\xDF\xA3", elem(b"\x42\x82", b"webm"))
        info_body = elem(b"\x2A\xD7\xB1", struct.pack(">I", 1000000))
        if include_duration:
            info_body += elem(b"\x44\x89", struct.pack(">d", 1000.0))
        info = elem(b"\x15\x49\xA9\x66", info_body)
        vtrack = elem(b"\xAE",
                      elem(b"\xD7", b"\x01") +
                      elem(b"\x83", b"\x01") +
                      elem(b"\x86", b"V_VP9"))
        audio_el = elem(b"\xE1",
                        elem(b"\xB5", struct.pack(">d", 48000.0)) +
                        elem(b"\x9F", b"\x02") +
                        elem(b"\x62\x64", b"\x10"))
        atrack = elem(b"\xAE",
                      elem(b"\xD7", b"\x02") +
                      elem(b"\x83", b"\x02") +
                      elem(b"\x86", b"A_PCM/INT/LIT") +
                      audio_el)
        tracks = elem(b"\x16\x54\xAE\x6B", vtrack + atrack)
        st_art = elem(b"\x67\xC8", elem(b"\x45\xA3", b"ARTIST") + elem(b"\x44\x87", artist.encode("utf-8")))
        st_tit = elem(b"\x67\xC8", elem(b"\x45\xA3", b"TITLE") + elem(b"\x44\x87", title.encode("utf-8")))
        tags = elem(b"\x12\x54\xC3\x67", elem(b"\x73\x73", st_art + st_tit))
        # Interleave a 72 KiB VP9 video frame on track 1 BEFORE audio blocks across 2 clusters (0ms & 1200ms)
        vblk = elem(b"\xA3", b"\x81\x00\x00\x80" + (b"\xAA" * 73728))
        pcm = bytearray()
        for i in range(960):
            sv = int(8000 * math.sin(2.0 * math.pi * 440.0 * i / 48000.0))
            pcm += struct.pack("<hh", sv, sv)
        sblk = elem(b"\xA3", b"\x82\x00\x00\x00" + bytes(pcm))
        cluster0 = elem(b"\x1F\x43\xB6\x75", elem(b"\xE7", b"\x00") + vblk + sblk * 8)
        cluster1 = elem(b"\x1F\x43\xB6\x75", elem(b"\xE7", struct.pack(">H", 1200)) + sblk * 8)
        seg = elem(b"\x18\x53\x80\x67", info + tracks + tags + cluster0 + cluster1)
        path.write_bytes(ebml + seg)

    write_test_midi(fmt_dir / "01_opl_song.mid")
    write_test_ogg_opus(fmt_dir / "02_track.opus", "Opus Artist", "Energetic", 96000, big_art_bytes=100000)
    write_test_ogg_opus(fmt_dir / "03_stream.oga", "Oga Artist", "Calm", 144000)
    write_test_mp4(fmt_dir / "04_audio.m4a", "M4A Singer", "M4A Song", False)
    write_test_mp4(fmt_dir / "05_video_audio.mp4", "MP4 Band", "Video Song", True)
    write_test_webm(fmt_dir / "06_clip.webm", "WebM Creator", "WebM Audio", include_duration=True)
    write_test_webm(fmt_dir / "07_nodur.webm", "WebM Live", "Streamed WebM", include_duration=False)

    env_fmt = dict(env)
    env_fmt["MUSICPLAYER_DIR"] = str(fmt_dir)
    env_fmt["XDG_STATE_HOME"] = str(fmt_state)
    sfmt = FastCSession(env_fmt)
    try:
        sfmt.wait_scan(7)
        for _ in range(40):
            sfmt.step(2)
            if (fmt_state / "musicplayer" / "meta.tsv").exists():
                break
            time.sleep(0.02)
        mfmt = (fmt_state / "musicplayer" / "meta.tsv").read_text(encoding="utf-8")
        assert "OPL Theme" in mfmt, f"MIDI tag missing from meta.tsv: {mfmt}"
        assert "Opus Artist" in mfmt and "mood=Energetic" in mfmt, f"Opus tags missing: {mfmt}"
        assert "Oga Artist" in mfmt, f".oga Opus tags missing: {mfmt}"
        assert "M4A Singer" in mfmt and "MP4 Band" in mfmt, f"M4A/MP4 tags missing: {mfmt}"
        assert "WebM Creator" in mfmt, f"WebM tags missing: {mfmt}"
        assert "07_nodur.webm" in mfmt and "WebM Live" in mfmt, f"Duration-less WebM missing from meta.tsv: {mfmt}"
        # Verify duration-less WebM recovered duration from tail cluster (> 1.0s)!
        nodur_line = [ln for ln in mfmt.splitlines() if "07_nodur.webm" in ln]
        assert nodur_line and float(nodur_line[0].split("\t")[3]) >= 1.0, (
            f"Duration-less WebM failed tail-cluster duration recovery: {nodur_line}"
        )
        # Click MIDI, real Opus (with 100 KiB multi-page OpusTags cover art!), and WebM tracks
        sfmt.cmd("input click-widget mp_sort_tag_name")
        sfmt.step(2)
        assert "mp_ver_btn" in sfmt.widgets(), f"In-app version indicator missing from transport bar: {list(sfmt.widgets().keys())}"
        assert "issues=0" in sfmt.cmd("audit layout"), f"Version indicator layout audit failed: {sfmt.cmd('audit layout')}"
        sfmt.cmd("input click-widget ln_0")
        sfmt.step(4)
        assert "01_opl_song.mid" in sfmt.state()["title_buf"], f"MIDI playback did not start: {sfmt.state()['title_buf']}"
        sfmt.cmd("input click-widget ln_1")
        for _ in range(15):
            sfmt.step(2)
            if "02_track.opus" in sfmt.state()["title_buf"]:
                break
            time.sleep(0.02)
        assert "02_track.opus" in sfmt.state()["title_buf"], f"Opus playback did not start: {sfmt.state()['title_buf']}"
        assert "mp_notice_bar" not in sfmt.widgets(), f"Opus playback raised error notice: {sfmt.texts()}"
        sfmt.cmd("input click-widget ln_5")
        sfmt.step(4)
        assert "06_clip.webm" in sfmt.state()["title_buf"], f"WebM playback did not start: {sfmt.state()['title_buf']}"
        sfmt.ctrl_key("z")
        sfmt.step(3)
        assert "02_track.opus" in sfmt.state()["title_buf"], f"Ctrl+Z from WebM back to Opus failed: {sfmt.state()['title_buf']}"

        # Quoted multi-word tag filtering (double quotes, single quotes, unclosed typing, negation)
        def set_filter_and_count(q: str) -> int:
            if "mp_flt_clr" in sfmt.widgets():
                sfmt.cmd("input click-widget mp_flt_clr")
                sfmt.step(2)
            sfmt.cmd("input click-widget mp_filter")
            sfmt.step(1)
            if q:
                sfmt.cmd(f"input text {q}")
                sfmt.step(3)
            sfmt.cmd("input key esc")
            sfmt.step(2)
            txts = sfmt.texts()
            for t in txts:
                if t.startswith("Music ("):
                    m_cnt = re.match(r"Music \((\d+)", t)
                    if m_cnt:
                        return int(m_cnt.group(1))
            return -1

        assert set_filter_and_count('artist:"Opus Artist"') == 1, "Double-quoted artist:\"Opus Artist\" did not match exactly 1 track"
        assert set_filter_and_count("artist:'M4A Singer'") == 1, "Single-quoted artist:'M4A Singer' did not match exactly 1 track"
        assert set_filter_and_count('"WebM Creator"') == 1, "Quoted plain phrase \"WebM Creator\" did not match exactly 1 track"
        assert set_filter_and_count('-artist:"Opus Artist"') == 6, "Negated quoted -artist:\"Opus Artist\" did not match 6 tracks"
        assert set_filter_and_count('artist:"') == 7, "Unclosed artist:\" while typing falsely hid tagged tracks"
        assert set_filter_and_count('artist:""') == 1, "Closed empty artist:\"\" did not match exactly 1 untagged MIDI track"
        set_filter_and_count("")

        assert "issues=0" in sfmt.cmd("audit layout"), "Extra formats layout audit failed"
        print("[15/16] Song-click/UI undo, pinned dropdowns, quoted tag filters & MIDI/Opus/OGA/M4A/MP4/WebM: PASS")
    finally:
        sfmt.close()


    # 19. MIDI SoundFont support (TinySoundFont .sf2, auto-discovery, MIDI-only dropdown,
    #     per-song override + Set Default, file picker, persistence, undo/redo & relocation self-healing)
    def write_minimal_sf2(path: Path, bank_name: str, freq_hz: float = 440.0):
        def chunk(fourcc: bytes, data: bytes) -> bytes:
            pad = b"\x00" if (len(data) & 1) else b""
            return fourcc + struct.pack("<I", len(data)) + data + pad
        def lst(fourcc: bytes, body: bytes) -> bytes:
            return chunk(b"LIST", fourcc + body)
        def pad20(s: str) -> bytes:
            b = s.encode("ascii", errors="ignore")[:19]
            return b + b"\x00" * (20 - len(b))

        sr = 44100
        n_samp = 256
        pcm = bytearray()
        for i in range(n_samp):
            v = int(18000 * math.sin(2.0 * math.pi * freq_hz * i / sr))
            pcm += struct.pack("<h", v)
        pcm += b"\x00\x00" * 46  # SF2 requires 46 zero samples after sample end

        info_body = (
            chunk(b"ifil", struct.pack("<HH", 2, 1)) +
            chunk(b"isng", b"EMU8000\x00") +
            chunk(b"INAM", bank_name.encode("ascii") + b"\x00") +
            chunk(b"IENG", b"FastC Test Author\x00") +
            chunk(b"ICMT", b"Compact test SoundFont bank\x00")
        )
        sdta_body = chunk(b"smpl", bytes(pcm))

        # 1 preset (bank 0, preset 0 -> inst 0) + EOP terminal
        phdr = (
            struct.pack("<20sHHHIII", pad20("Piano"), 0, 0, 0, 0, 0, 0) +
            struct.pack("<20sHHHIII", pad20("EOP"), 0, 0, 1, 0, 0, 0)
        )
        pbag = struct.pack("<HH", 0, 0) + struct.pack("<HH", 1, 0)
        pmod = struct.pack("<HHhHH", 0, 0, 0, 0, 0)
        pgen = (
            struct.pack("<Hh", 41, 0) +   # instrument = 0
            struct.pack("<Hh", 0, 0)      # terminal
        )
        inst = (
            struct.pack("<20sH", pad20("SineInst"), 0) +
            struct.pack("<20sH", pad20("EOI"), 1)
        )
        ibag = struct.pack("<HH", 0, 0) + struct.pack("<HH", 2, 0)
        imod = struct.pack("<HHhHH", 0, 0, 0, 0, 0)
        igen = (
            struct.pack("<Hh", 54, 1) +   # sampleModes = loop continuously
            struct.pack("<Hh", 53, 0) +   # sampleID = 0
            struct.pack("<Hh", 0, 0)      # terminal
        )
        shdr = (
            struct.pack("<20sIIIIIBbHH", pad20("Sine"), 0, n_samp, 0, n_samp, sr, 69, 0, 0, 1) +
            struct.pack("<20sIIIIIBbHH", pad20("EOS"), 0, 0, 0, 0, 0, 0, 0, 0, 0)
        )
        pdta_body = (
            chunk(b"phdr", phdr) + chunk(b"pbag", pbag) + chunk(b"pmod", pmod) + chunk(b"pgen", pgen) +
            chunk(b"inst", inst) + chunk(b"ibag", ibag) + chunk(b"imod", imod) + chunk(b"igen", igen) +
            chunk(b"shdr", shdr)
        )
        sfbk = b"sfbk" + lst(b"INFO", info_body) + lst(b"sdta", sdta_body) + lst(b"pdta", pdta_body)
        path.write_bytes(b"RIFF" + struct.pack("<I", len(sfbk)) + sfbk)

    sf_dir = root_tmp / "sf_music"
    sf_state = root_tmp / "sf_state"
    sf_ext_dir = root_tmp / "sf_external"
    sf_dir.mkdir(parents=True, exist_ok=True)
    sf_state.mkdir(parents=True, exist_ok=True)
    sf_ext_dir.mkdir(parents=True, exist_ok=True)

    write_test_midi(sf_dir / "01_midi_alpha.mid")
    # Make second MIDI distinct (different bytes / content hash)
    write_test_midi(sf_dir / "02_midi_beta.mid")
    beta_bytes = (sf_dir / "02_midi_beta.mid").read_bytes().replace(b"OPL Theme", b"SF2 Theme")
    (sf_dir / "02_midi_beta.mid").write_bytes(beta_bytes)
    write_tagged_wav(sf_dir / "03_plain.wav", 2.0, [])

    # 19a: Zero SoundFonts discovered -> Auto resolves to OPL3 FM, dropdown hidden on WAV & shown on MIDI
    env_sf0 = dict(env)
    env_sf0["MUSICPLAYER_DIR"] = str(sf_dir)
    env_sf0["XDG_STATE_HOME"] = str(sf_state)
    env_sf0["FASTC_SOUNDFONT_NO_SYSTEM"] = "1"
    env_sf0.pop("FASTC_SOUNDFONT", None)

    ssf0 = FastCSession(env_sf0)
    try:
        ssf0.wait_scan(3)
        ssf0.cmd("input click-widget mp_sort_tag_name")
        ssf0.step(2)
        # Play WAV (row 2): SoundFont dropdown must NOT appear
        ssf0.cmd("input click-widget ln_2")
        ssf0.step(4)
        assert "03_plain.wav" in ssf0.state()["title_buf"], f"WAV did not play: {ssf0.state()['title_buf']}"
        assert "mp_sf_dd" not in ssf0.widgets(), "SoundFont dropdown should be hidden for non-MIDI track"

        # Play MIDI (row 0): SoundFont dropdown MUST appear showing Default (OPL3 FM)
        ssf0.cmd("input click-widget ln_0")
        ssf0.step(4)
        # Pause so the 1.0s test MIDI cannot auto-advance to EOF under parallel CI load
        ssf0.cmd("input key space")
        ssf0.step(2)
        assert "01_midi_alpha.mid" in ssf0.state()["title_buf"], f"MIDI did not play: {ssf0.state()['title_buf']}"
        w0 = ssf0.widgets()
        assert "mp_sf_dd" in w0, f"SoundFont dropdown missing on active MIDI track: {list(w0.keys())}"
        assert "Default (OPL3 FM)" in w0["mp_sf_dd"]["label"], f"Expected Auto->OPL3 FM, got: {w0['mp_sf_dd']}"
        assert "issues=0" in ssf0.cmd("audit layout"), f"MIDI transport layout audit failed: {ssf0.cmd('audit layout')}"
    finally:
        ssf0.close()

    # 19b: Auto-discovered SF2 + user-added SF2 via File Picker + per-song override + Set Default + Undo/Redo
    sf_auto_file = sf_dir / "AutoGM.sf2"
    sf_custom_file = sf_ext_dir / "CustomBrass.sf2"
    write_minimal_sf2(sf_auto_file, "AutoGM", 440.0)
    write_minimal_sf2(sf_custom_file, "CustomBrass", 554.37)

    ssf1 = FastCSession(env_sf0)
    try:
        ssf1.wait_scan(3)
        w1 = {}
        for _ in range(100):
            ssf1.step(2)
            w1 = ssf1.widgets()
            if "mp_sf_dd" in w1:
                break
            time.sleep(0.02)
        # Last played track (01_midi_alpha.mid) is restored paused; Auto now discovers AutoGM.sf2!
        assert "mp_sf_dd" in w1, f"SoundFont dropdown missing after restore: {list(w1.keys())}"
        assert "Default (AutoGM)" in w1["mp_sf_dd"]["label"], f"Expected Auto->AutoGM, got: {w1['mp_sf_dd']}"
        assert "issues=0" in ssf1.cmd("audit layout"), f"AutoGM layout audit failed: {ssf1.cmd('audit layout')}"

        # Open SoundFont dropdown -> pick OPL3 FM (Built-in) as per-song override for 01_midi_alpha.mid
        # Also verify AutoGM is NOT listed a second time when Default (AutoGM) is already option 0!
        ssf1.cmd("input click-widget mp_sf_dd")
        ssf1.step(2)
        w_open = ssf1.widgets()
        assert "mp_sf_dd:AutoGM" not in w_open, f"Duplicate AutoGM entry in SoundFont dropdown: {list(w_open.keys())}"
        ssf1.cmd("input click-widget mp_sf_dd:OPL3 FM (Built-in)")
        ssf1.step(4)
        w2 = ssf1.widgets()
        assert "OPL3 FM (Built-in)" in w2["mp_sf_dd"]["label"], f"Per-song OPL3 override failed: {w2['mp_sf_dd']}"
        assert "mp_sf_set_def" in w2, "Set Default button should appear when per-song override is active"
        assert "issues=0" in ssf1.cmd("audit layout"), f"Per-song override layout audit failed: {ssf1.cmd('audit layout')}"

        # Switch to 02_midi_beta.mid -> must still follow Global Default (AutoGM)!
        ssf1.cmd("input click-widget ln_1")
        ssf1.step(4)
        # Pause so the 1.0s test MIDI cannot auto-advance to 03_plain.wav during modal tests under parallel CI load
        ssf1.cmd("input key space")
        ssf1.step(2)
        assert "02_midi_beta.mid" in ssf1.state()["title_buf"]
        assert "Default (AutoGM)" in ssf1.widgets()["mp_sf_dd"]["label"], (
            f"Second MIDI should still follow Global Default: {ssf1.widgets()['mp_sf_dd']}"
        )

        # Open + Add SoundFont... from transport dropdown -> pick CustomBrass.sf2 via built-in File Picker
        ssf1.cmd("input click-widget mp_sf_dd")
        ssf1.step(2)
        ssf1.cmd("input click-widget mp_sf_dd:+ Add SoundFont...")
        ssf1.step(3)
        assert "mp_sfp_path" in ssf1.widgets(), f"SoundFont File Picker did not open: {list(ssf1.widgets().keys())}"
        ssf1.cmd("input click-widget mp_sfp_path")
        ssf1.step(1)
        ssf1.ctrl_key("a")
        ssf1.cmd("input key backspace")
        ssf1.cmd(f"input text {sf_custom_file}")
        ssf1.step(4)
        assert "issues=0" in ssf1.cmd("audit layout"), f"SoundFont picker layout audit failed: {ssf1.cmd('audit layout')}"
        ssf1.cmd("input click-widget mp_sfp_add")
        ssf1.step(4)
        assert "CustomBrass" in ssf1.widgets()["mp_sf_dd"]["label"], (
            f"CustomBrass was not applied to active MIDI: {ssf1.widgets()['mp_sf_dd']}"
        )

        # Ctrl+Z reverts CustomBrass addition/override cleanly; Ctrl+Y reapplies it!
        ssf1.ctrl_key("z")
        ssf1.step(4)
        assert "Default (AutoGM)" in ssf1.widgets()["mp_sf_dd"]["label"], (
            f"Ctrl+Z did not revert SoundFont override: {ssf1.widgets()['mp_sf_dd']}"
        )
        ssf1.ctrl_key("y")
        ssf1.step(4)
        assert "CustomBrass" in ssf1.widgets()["mp_sf_dd"]["label"], (
            f"Ctrl+Y did not redo SoundFont override: {ssf1.widgets()['mp_sf_dd']}"
        )

        # Open MIDI SoundFonts modal via Command Palette, test Ctrl+F search, Esc-clears-filter, and Remove + Undo/Redo
        ssf1.ctrl_key("p")
        ssf1.step(2)
        ssf1.cmd("input text MIDI SoundFonts")
        ssf1.step(2)
        ssf1.cmd("input key enter")
        ssf1.step(3)
        w_sfm = ssf1.widgets()
        assert "mp_sf_def_dd" in w_sfm and "mp_sfm_filter" in w_sfm, (
            f"MIDI SoundFonts modal/search did not open: {list(w_sfm.keys())}"
        )
        assert "issues=0" in ssf1.cmd("audit layout"), f"MIDI SoundFonts modal layout audit failed: {ssf1.cmd('audit layout')}"
        # Ctrl+F focuses SoundFont search box and fuzzy-filters live ("cbrs" -> CustomBrass)
        ssf1.ctrl_key("f")
        ssf1.step(1)
        ssf1.cmd("input text cbrs")
        ssf1.step(2)
        w_sfm_flt = ssf1.widgets()
        sf_btns = [v["label"] for k, v in w_sfm_flt.items() if k.startswith("mp_sfb_")]
        assert len(sf_btns) == 1 and "CustomBrass" in sf_btns[0], f"SoundFont fuzzy search filter failed: {sf_btns}"
        assert "mp_sfx_0" in w_sfm_flt, f"Remove button missing on filtered SoundFont: {w_sfm_flt.keys()}"
        # First Esc clears the SoundFont search filter while keeping the modal open
        ssf1.cmd("input key esc")
        ssf1.step(2)
        assert ssf1.state()["modal"] == "4" and ssf1.state()["sf_filter_buf"].strip('"') == "", (
            f"Esc should clear SoundFont filter first: modal={ssf1.state()['modal']} q={ssf1.state()['sf_filter_buf']}"
        )
        # Remove SoundFont via × button -> disappears & toast shows -> Ctrl+Z restores -> Ctrl+Y removes -> Ctrl+Z restores!
        sf_count_before = sum(1 for k in ssf1.widgets() if k.startswith("mp_sfb_"))
        assert sf_count_before >= 1
        ssf1.cmd("input click-widget mp_sfx_0")
        ssf1.step(3)
        sf_count_after_rm = sum(1 for k in ssf1.widgets() if k.startswith("mp_sfb_"))
        assert sf_count_after_rm == sf_count_before - 1, (
            f"SoundFont remove button did not remove entry: {sf_count_before} -> {sf_count_after_rm}"
        )
        assert "Removed SoundFont" in ssf1.state()["toast_text"], f"Expected SoundFont removal toast: {ssf1.state()['toast_text']}"
        ssf1.ctrl_key("z")
        ssf1.step(3)
        assert sum(1 for k in ssf1.widgets() if k.startswith("mp_sfb_")) == sf_count_before, (
            "Ctrl+Z did not restore removed SoundFont"
        )
        ssf1.ctrl_key("y")
        ssf1.step(3)
        assert sum(1 for k in ssf1.widgets() if k.startswith("mp_sfb_")) == sf_count_before - 1, (
            "Ctrl+Y did not re-remove SoundFont"
        )
        ssf1.ctrl_key("z")
        ssf1.step(3)
        ssf1.cmd("input click-widget mp_sfm_done")
        ssf1.step(2)
    finally:
        ssf1.close()

    # Verify state.ini persisted user SF2 + per-song overrides
    sf_ini = (sf_state / "musicplayer" / "state.ini").read_text(encoding="utf-8")
    assert "sf\t" in sf_ini and "CustomBrass.sf2" in sf_ini, f"User SF2 not persisted in state.ini: {sf_ini}"
    assert "sft\t" in sf_ini and "@opl3" in sf_ini, f"Per-song OPL3 override not persisted in state.ini: {sf_ini}"

    # 19c: Relocate CustomBrass.sf2 into sf_dir -> restart auto-heals saved path & keeps override working!
    sf_healed_file = sf_dir / "CustomBrass_Moved.sf2"
    sf_custom_file.rename(sf_healed_file)
    ssf2 = FastCSession(env_sf0)
    try:
        ssf2.wait_scan(3)
        w_h = {}
        for _ in range(100):
            ssf2.step(2)
            w_h = ssf2.widgets()
            if "mp_sf_dd" in w_h and "CustomBrass_Moved" in w_h["mp_sf_dd"]["label"]:
                break
            time.sleep(0.02)
        # Active restored track is 02_midi_beta.mid; its CustomBrass override should heal by content hash!
        assert "mp_sf_dd" in w_h and "CustomBrass_Moved" in w_h["mp_sf_dd"]["label"], (
            f"Relocated SoundFont did not self-heal by hash: {w_h.get('mp_sf_dd')}"
        )
        # Switch back to 01_midi_alpha.mid -> still remembers its @opl3 per-song override!
        ssf2.cmd("input click-widget ln_0")
        ssf2.step(4)
        assert "01_midi_alpha.mid" in ssf2.state()["title_buf"]
        assert "OPL3 FM (Built-in)" in ssf2.widgets()["mp_sf_dd"]["label"], (
            f"Persisted OPL3 override lost across restart: {ssf2.widgets()['mp_sf_dd']}"
        )
        # Mouse Back button takes us back to 02_midi_beta.mid; Mouse Forward returns to 01_midi_alpha.mid!
        ssf2.cmd("input mouse-back")
        ssf2.step(4)
        assert "02_midi_beta.mid" in ssf2.state()["title_buf"], (
            f"Mouse Back did not undo back to previous song: {ssf2.state()['title_buf']}"
        )
        ssf2.cmd("input mouse-forward")
        ssf2.step(4)
        assert "01_midi_alpha.mid" in ssf2.state()["title_buf"], (
            f"Mouse Forward did not redo to next song: {ssf2.state()['title_buf']}"
        )
        # Drop a second valid .sf2 onto the window while on a MIDI track -> flying pill animates straight
        # into the visible SoundFont dropdown and suppresses the redundant text toast (zero clutter, audit=0)!
        sf_drop_file = sf_ext_dir / "DroppedOrgan.sf2"
        write_minimal_sf2(sf_drop_file, "DroppedOrgan", 659.25)
        drop_sf = ssf2.cmd(f"input drop-at 420 260 {sf_drop_file}")
        assert "handled=1" in drop_sf, f"Dropping .sf2 onto window failed: {drop_sf}"
        ssf2.step(2)
        assert float(ssf2.state()["sf_fly_t"]) > 0.0, (
            f"SoundFont drop did not trigger flying pill animation: {ssf2.state()['sf_fly_t']}"
        )
        assert "DroppedOrgan" in ssf2.state()["toast_badge"], (
            f"SoundFont drop did not set flying pill badge: {ssf2.state()['toast_badge']}"
        )
        assert ssf2.state()["toast_text"].strip('"') == "", (
            f"Redundant toast should be suppressed when MIDI dropdown is visible: {ssf2.state()['toast_text']}"
        )
        assert "issues=0" in ssf2.cmd("audit layout"), (
            f"Layout audit failed during SoundFont drop animation: {ssf2.cmd('audit layout')}"
        )

        # Remove a previously registered SoundFont and drag-drop it back in -> ZERO duplicate entries in mp_sf_dd!
        ssf2.ctrl_key("p")
        ssf2.step(2)
        ssf2.cmd("input text MIDI SoundFonts")
        ssf2.step(2)
        ssf2.cmd("input key enter")
        ssf2.step(3)
        ssf2.ctrl_key("f")
        ssf2.step(1)
        ssf2.cmd("input text DroppedOrgan")
        ssf2.step(2)
        ssf2.cmd("input click-widget mp_sfx_0")
        ssf2.step(3)
        ssf2.cmd("input click-widget mp_sfm_done")
        ssf2.step(2)
        drop_sf2 = ssf2.cmd(f"input drop-at 420 260 {sf_drop_file}")
        assert "handled=1" in drop_sf2
        ssf2.step(3)
        ssf2.cmd("input click-widget mp_sf_dd")
        ssf2.step(2)
        sf_dd_opts = [w["label"] for k, w in ssf2.widgets().items() if k.startswith("mp_sf_dd:")]
        organ_hits = [lbl for lbl in sf_dd_opts if "DroppedOrgan" in lbl]
        assert len(organ_hits) == 1, f"Duplicate SoundFont entries after remove+redrop: {sf_dd_opts}"
        ssf2.cmd("input key esc")
        ssf2.step(2)

        # Switch to a non-MIDI WAV track -> dropping a SoundFont shows bottom-right toast cleanly!
        ssf2.cmd("input click-widget ln_2")
        ssf2.step(4)
        sf_drop_nonmidi = sf_ext_dir / "NonMidiPiano.sf2"
        write_minimal_sf2(sf_drop_nonmidi, "NonMidiPiano", 523.25)
        drop_nm = ssf2.cmd(f"input drop-at 360 220 {sf_drop_nonmidi}")
        assert "handled=1" in drop_nm
        ssf2.step(2)
        assert "NonMidiPiano" in ssf2.state()["toast_text"], (
            f"SoundFont drop on non-MIDI track should show bottom-right toast: {ssf2.state()['toast_text']}"
        )
        toast_runs = [ln for ln in ssf2.cmd("dump layout text").splitlines() if "NonMidiPiano" in ln and "SoundFont added" in ln]
        assert toast_runs, f"Bottom-right toast text missing from layout: {ssf2.texts()}"
        toast_x_px = int(toast_runs[0].split()[1])
        assert toast_x_px > 640, f"Toast should be positioned in bottom-right corner, got x={toast_x_px}: {toast_runs[0]}"
        assert "issues=0" in ssf2.cmd("audit layout"), f"Layout audit failed with bottom-right toast: {ssf2.cmd('audit layout')}"

        # Adaptive drag-hover overlay tests: mixed folder (songs + SoundFont + non-music junk), SF-only, unsupported, unknown!
        mixed_dir = root_tmp / "mixed_drop"
        mixed_dir.mkdir(parents=True, exist_ok=True)
        write_wav(mixed_dir / "song_one.wav", 0.5, 440.0)
        write_wav(mixed_dir / "song_two.wav", 0.5, 554.37)
        write_minimal_sf2(mixed_dir / "HoverFont.sf2", "HoverFont", 587.33)
        (mixed_dir / "readme.txt").write_text("not music", encoding="utf-8")
        (mixed_dir / "cover.jpg").write_bytes(b"\xFF\xD8\xFF\xE0fakejpg")
        (mixed_dir / "notes.pdf").write_bytes(b"%PDF-1.4 fake")

        # Hover mixed folder over Library (x=200, y=300)
        ssf2.cmd(f"input drag-hover 200 300 {mixed_dir}")
        ssf2.step(2)
        ov_lib = " | ".join(ssf2.texts())
        assert 'Switch Library to "mixed_drop"' in ov_lib, f"Library folder hover title missing: {ov_lib}"
        assert "2 audio files" in ov_lib and "HoverFont" in ov_lib and "3 non-audio files will be skipped" in ov_lib, (
            f"Library folder hover details missing: {ov_lib}"
        )
        assert "issues=0" in ssf2.cmd("audit layout"), f"Audit failed during Library drag-hover: {ssf2.cmd('audit layout')}"

        # Hover mixed folder over Playlist (x=1050, y=300)
        ssf2.cmd(f"input drag-hover 1050 300 {mixed_dir}")
        ssf2.step(2)
        ov_pl = " | ".join(ssf2.texts())
        assert 'Queue Folder "mixed_drop" in Playlist' in ov_pl, f"Playlist folder hover title missing: {ov_pl}"
        assert "2 audio files" in ov_pl and "HoverFont" in ov_pl and "3 non-audio files will be skipped" in ov_pl, (
            f"Playlist folder hover details missing: {ov_pl}"
        )
        assert "issues=0" in ssf2.cmd("audit layout"), f"Audit failed during Playlist drag-hover: {ssf2.cmd('audit layout')}"

        # Hover SoundFont-only
        ssf2.cmd(f"input drag-hover 500 300 {mixed_dir / 'HoverFont.sf2'}")
        ssf2.step(2)
        ov_sf = " | ".join(ssf2.texts())
        assert "SOUNDFONT" in ov_sf and "Add SoundFont" in ov_sf and "HoverFont" in ov_sf, (
            f"SoundFont-only hover overlay wrong: {ov_sf}"
        )
        assert "issues=0" in ssf2.cmd("audit layout"), f"Audit failed during SoundFont hover: {ssf2.cmd('audit layout')}"

        # Hover unsupported-only files
        ssf2.cmd(f"input drag-hover 500 300 {mixed_dir / 'readme.txt'}|{mixed_dir / 'notes.pdf'}")
        ssf2.step(2)
        ov_bad = " | ".join(ssf2.texts())
        assert "UNSUPPORTED" in ov_bad and "2 unsupported files will be ignored" in ov_bad, (
            f"Unsupported hover overlay wrong: {ov_bad}"
        )
        assert "issues=0" in ssf2.cmd("audit layout"), f"Audit failed during unsupported hover: {ssf2.cmd('audit layout')}"

        # Hover with unknown paths (X11 fallback) + clear with drag-leave
        ssf2.cmd("input drag-hover 1050 300")
        ssf2.step(2)
        ov_unk = " | ".join(ssf2.texts())
        assert "Queue Folders or Songs in Playlist" in ov_unk, f"Unknown-paths hover overlay wrong: {ov_unk}"
        assert "issues=0" in ssf2.cmd("audit layout"), f"Audit failed during unknown hover: {ssf2.cmd('audit layout')}"
        ssf2.cmd("input drag-leave")
        ssf2.step(2)
        assert "Queue Folders or Songs in Playlist" not in " | ".join(ssf2.texts()), "drag-leave did not clear overlay"

        # Actually drop mixed folder onto Playlist -> queues 2 audio songs + registers HoverFont + skips 3 junk files!
        drop_mix = ssf2.cmd(f"input drop-at 1050 300 {mixed_dir}")
        assert "handled=1" in drop_mix, f"Dropping mixed folder onto Playlist failed: {drop_mix}"
        ssf2.step(4)
        mix_txts = " | ".join(ssf2.texts())
        assert "song_one.wav" in mix_txts and "song_two.wav" in mix_txts, f"Mixed folder audio not queued: {mix_txts}"
        assert "readme.txt" not in mix_txts and "cover.jpg" not in mix_txts and "notes.pdf" not in mix_txts, (
            f"Non-audio files leaked into UI: {mix_txts}"
        )
        assert "issues=0" in ssf2.cmd("audit layout"), f"Audit failed after mixed folder drop: {ssf2.cmd('audit layout')}"

        # Corrupt/truncated .sf2 dropped onto window must not crash and must stay cleanly playable
        ssf2.cmd("input click-widget ln_0")
        ssf2.step(3)
        bad_sf = sf_ext_dir / "CorruptTrunc.sf2"
        bad_sf.write_bytes(b"RIFF\x20\x00\x00\x00sfbkLIST\x04\x00\x00\x00pdta\xFF\xFF\xFF\xFF")
        ssf2.cmd(f"input drop {bad_sf}")
        ssf2.step(4)
        assert "issues=0" in ssf2.cmd("audit layout"), "Layout audit failed after corrupt .sf2 drop"
        # Also verify system TimGM6mb.sf2 loads cleanly if installed on this machine
        sys_sf = Path("/usr/share/sounds/sf2/TimGM6mb.sf2")
        if sys_sf.exists():
            ssf2.cmd(f"input drop {sys_sf}")
            ssf2.step(4)
            assert "TimGM6mb" in ssf2.widgets()["mp_sf_dd"]["label"], (
                f"Drag-and-drop system SF2 did not apply: {ssf2.widgets()['mp_sf_dd']}"
            )
        print("[19/20] MIDI SoundFonts (TinySoundFont .sf2, Auto->OPL3/SF2, MIDI-only dropdown, tooltips, Mouse Back/Fwd undo, corrupt .sf2 resilience & hash self-healing): PASS")
    finally:
        ssf2.close()

    # 20. Multi-language i18n (Japanese live preview, Esc revert, Command Palette switch,
    #     zero-issue layout audit across main/palette/soundfonts/help modals, Ctrl+Z/Y undo, persistence)
    _, sdir_i18n, env_i18n, _ = make_base_env(root_tmp, 'i18n')
    state_i18n = sdir_i18n / 'musicplayer' / 'state.ini'
    si = FastCSession(env_i18n)
    try:
        si.wait_scan(4)
        si.cmd("input click-widget mp_options_btn")
        si.step(2)
        assert "mp_lang_dd" in si.widgets(), f"Language dropdown missing in Options: {list(si.widgets().keys())}"
        assert si.widgets()["mp_lang_dd"]["label"] == "English", f"Expected English default: {si.widgets()['mp_lang_dd']}"

        # Open mp_lang_dd, hover '日本語' -> live preview switches UI to Japanese; Esc reverts to English!
        si.cmd("input click-widget mp_lang_dd")
        si.step(2)
        w_dd = si.widgets()
        ja_opt = w_dd.get("mp_lang_dd:日本語")
        assert ja_opt is not None, f"Japanese option missing from mp_lang_dd: {list(w_dd.keys())}"
        si.cmd(f"input move {ja_opt['cx']} {ja_opt['cy']}")
        si.step(2)
        prev_txt = " | ".join(si.texts())
        assert "ライブラリ" in prev_txt and "プレイリスト" in prev_txt, f"Live preview did not switch to Japanese: {prev_txt}"
        assert "issues=0" in si.cmd("audit layout"), f"Layout audit failed during Japanese live preview: {si.cmd('audit layout')}"
        si.cmd("input key esc")
        si.step(2)
        rev_txt = " | ".join(si.texts())
        assert "Music (" in rev_txt and "Playlist (" in rev_txt, f"Esc did not revert live preview to English: {rev_txt}"
        si.cmd("input key esc")
        si.step(2)

        # Commit Japanese via Command Palette inline Setting: Language dropdown
        si.cmd("input click-widget mp_cmd_btn")
        si.step(2)
        si.cmd("input text Language")
        si.step(2)
        w_pal = si.widgets()
        assert "mp_m_pal__dd1010" in w_pal, f"Language dropdown missing in Command Palette: {list(w_pal.keys())}"
        si.cmd("input click-widget mp_m_pal__dd1010")
        si.step(2)
        si.cmd("input click-widget mp_m_pal__dd1010:日本語")
        si.step(2)
        pal_ja_txt = " | ".join(si.texts())
        assert "コマンドパレット" in pal_ja_txt and "設定: 表示言語" in pal_ja_txt, (
            f"Command Palette did not localize to Japanese: {pal_ja_txt}"
        )
        assert "issues=0" in si.cmd("audit layout"), f"Layout audit failed in Japanese Command Palette: {si.cmd('audit layout')}"
        si.cmd("input key esc")
        si.step(2)

        # Verify Options modal localized style/theme names & tooltips in Japanese
        si.cmd("input click-widget mp_options_btn")
        si.step(2)
        assert si.widgets()["mp_theme_dd"]["label"] == "スレートダーク", (
            f"Theme dropdown trigger not localized to Japanese: {si.widgets()['mp_theme_dd']}"
        )
        si.cmd("input click-widget mp_theme_dd")
        si.step(2)
        w_th = si.widgets()
        for ja_th in ("スレートダーク", "ペーパーライト", "ミッドナイト", "ハイコントラスト"):
            assert f"mp_theme_dd:{ja_th}" in w_th, f"Missing localized theme option {ja_th}: {list(w_th.keys())}"
        assert "issues=0" in si.cmd("audit layout"), f"Layout audit failed with Japanese theme dropdown open: {si.cmd('audit layout')}"
        si.cmd("input key esc")
        si.step(2)
        si.cmd("input key esc")
        si.step(2)

        w_main = si.widgets()
        for wk, expected_tip in (
            ("mp_options_btn", "オプション"),
            ("mp_loop", "リピート"),
            ("mp_open_folder", "音楽フォルダを開く"),
            ("mp_filter", "曲を検索"),
        ):
            cx, cy = w_main[wk]["cx"], w_main[wk]["cy"]
            si.cmd(f"input move {cx} {cy}")
            si.step(40, 20)
            tip = si.cmd("dump tooltip")
            assert expected_tip in tip, f"Tooltip for {wk} not localized to Japanese: {tip}"

        assert "issues=0" in si.cmd("audit layout"), f"Layout audit failed in Japanese Main view: {si.cmd('audit layout')}"
        si.cmd("input click-widget mp_help_btn")
        si.step(2)
        help_ja = " | ".join(si.texts())
        assert "クイックガイド" in help_ja and "再生操作" in help_ja, f"Help modal not localized to Japanese: {help_ja}"
        hclose = si.widgets()["mp_m_help__close"]
        si.cmd(f"input move {hclose['cx']} {hclose['cy']}")
        si.step(40, 20)
        assert "閉じる" in si.cmd("dump tooltip"), f"Modal close tooltip not localized: {si.cmd('dump tooltip')}"
        assert "issues=0" in si.cmd("audit layout"), f"Layout audit failed in Japanese Quick Guide: {si.cmd('audit layout')}"
        si.cmd("input key esc")
        si.step(2)

        # Ctrl+Z undoes back to English; Ctrl+Y redoes back to Japanese
        si.ctrl_key("z")
        si.step(2)
        assert any("Music (" in t for t in si.texts()), f"Ctrl+Z did not undo language: {si.texts()[:8]}"
        si.ctrl_key("y")
        si.step(2)
        assert any("ライブラリ" in t for t in si.texts()), f"Ctrl+Y did not redo language: {si.texts()[:8]}"
    finally:
        si.close()

    # Verify lang\tja persisted in state.ini and reloads on restart!
    saved_i18n = state_i18n.read_text(encoding="utf-8")
    assert "lang\tja" in saved_i18n, f"state.ini missing lang\\tja:\n{saved_i18n}"
    si2 = FastCSession(env_i18n)
    try:
        si2.wait_scan(4)
        assert any("ライブラリ" in t for t in si2.texts()), f"Reloaded Japanese UI text missing: {si2.texts()}"
        assert "issues=0" in si2.cmd("audit layout"), f"Reloaded Japanese layout audit failed: {si2.cmd('audit layout')}"
    finally:
        si2.close()

    # Verify OS locale auto-detection (LC_ALL=ja_JP.UTF-8) when user has NOT set language manually,
    # and that an explicit manual switch to English overrides the OS locale on restart!
    _, sdir_os, env_os_base, _ = make_base_env(root_tmp, 'i18n_os')
    state_os = sdir_os / 'musicplayer' / 'state.ini'
    env_ja = dict(env_os_base)
    env_ja["LC_ALL"] = "ja_JP.UTF-8"
    sos = FastCSession(env_ja)
    try:
        sos.wait_scan(4)
        assert any("ライブラリ" in t for t in sos.texts()), f"Auto-detected Japanese UI text missing: {sos.texts()}"
        # Trigger a non-lang save (shuffle) and verify state.ini still does NOT freeze lang\t!
        sos.cmd("input click-widget mp_shuffle")
        sos.step(2)
        if state_os.exists():
            assert "\nlang\t" not in ("\n" + state_os.read_text(encoding="utf-8")), (
                f"Auto-detected OS lang should not be frozen into state.ini:\n{state_os.read_text(encoding='utf-8')}"
            )
        # Now manually switch to English via Options -> persists lang\ten explicitly
        sos.cmd("input click-widget mp_options_btn")
        sos.step(2)
        sos.cmd("input click-widget mp_lang_dd")
        sos.step(2)
        sos.cmd("input click-widget mp_lang_dd:English")
        sos.step(2)
        assert sos.widgets()["mp_lang_dd"]["label"] == "English", "Manual switch to English failed"
    finally:
        sos.close()

    assert "lang\ten" in state_os.read_text(encoding="utf-8"), (
        f"Manual English override missing from state.ini:\n{state_os.read_text(encoding='utf-8')}"
    )
    sos2 = FastCSession(env_ja)
    try:
        sos2.wait_scan(4)
        assert any("Music (" in t for t in sos2.texts()), (
            f"Explicit English override was clobbered by LC_ALL=ja_JP.UTF-8: {sos2.texts()[:8]}"
        )
        print("[20/20] Multi-language i18n (OS auto-detect, manual override, Japanese live preview, Esc revert, Command Palette switch, modal layout audits, Ctrl+Z/Y undo & persistence): PASS")
    finally:
        sos2.close()



SHARDS = {
    "core": shard_core,
    "media": shard_media,
    "tags": shard_tags,
}


def run_tests(shard: str = "all"):
    selected = list(SHARDS.keys()) if shard == "all" else [shard]
    for name in selected:
        t0 = time.perf_counter()
        with tempfile.TemporaryDirectory(prefix=f"fastc_mp_{name}_") as td:
            SHARDS[name](Path(td))
        dt = time.perf_counter() - t0
        print(f"MusicPlayer shard '{name}': PASS ({dt:.2f}s)")
    print("MusicPlayer tests: ALL PASS")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="End-to-end headless tests for apps/musicplayer.")
    ap.add_argument("--shard", choices=("core", "media", "tags", "all"), default="all",
                    help="Run a single isolated shard or all shards (default: all).")
    args = ap.parse_args()
    run_tests(args.shard)
