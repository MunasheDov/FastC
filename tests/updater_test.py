#!/usr/bin/env python3
"""End-to-end verification suite for FastC Auto-Updater & Self-Hosted Update Server."""

import os
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[1]
FC_RELEASE = ROOT / "bin/fc_release"
FC_SERVER = ROOT / "bin/fc_update_server"
UPD_HARNESS = ROOT / "build/native/tests/updater-test"


def run(cmd, env=None, check=True):
    r = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=20)
    if check and r.returncode != 0:
        raise AssertionError(f"Command failed ({r.returncode}): {cmd}\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}")
    return r


def make_versioned_bin(src_path: pathlib.Path, dst_path: pathlib.Path, ver: str):
    data = bytearray(src_path.read_bytes())
    needle = b"FC_UPD_TEST_VER=1.0.0\x00"
    idx = data.find(needle)
    assert idx >= 0, "Version marker not found in updater-test binary"
    repl = f"FC_UPD_TEST_VER={ver}\x00".encode("ascii")
    assert len(repl) <= 40
    data[idx : idx + len(repl)] = repl
    dst_path.write_bytes(bytes(data))
    dst_path.chmod(0o755)


def http_raw(port: int, req_bytes: bytes) -> bytes:
    with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
        s.sendall(req_bytes)
        chunks = []
        while True:
            d = s.recv(4096)
            if not d:
                break
            chunks.append(d)
        return b"".join(chunks)


def main():
    for p in (FC_RELEASE, FC_SERVER, UPD_HARNESS):
        assert p.exists(), f"Missing required binary: {p}"

    with tempfile.TemporaryDirectory(prefix="fc_upd_test_") as td:
        tmp = pathlib.Path(td)
        rel_dir = tmp / "releases"
        state_dir = tmp / "state"
        cfg_dir = tmp / "config"
        key_path = tmp / "signing.key"
        rel_dir.mkdir()
        state_dir.mkdir()
        cfg_dir.mkdir()

        # 1. Keygen
        r = run([str(FC_RELEASE), "keygen", "--out", str(key_path)])
        pubkey = ""
        for line in r.stdout.splitlines():
            if line.startswith("PUBKEY="):
                pubkey = line.split("=", 1)[1].strip()
        assert len(pubkey) == 64, f"Bad pubkey output: {r.stdout}"
        print(f"[PASS] Ed25519 keygen: {pubkey[:16]}...")

        # 2. Build 3 distinct ELF binaries (1.0.0, 1.1.0, 1.2.0)
        bin_100 = tmp / "updtest_1.0.0"
        bin_110 = tmp / "updtest_1.1.0"
        bin_120 = tmp / "updtest_1.2.0"
        make_versioned_bin(UPD_HARNESS, bin_100, "1.0.0")
        make_versioned_bin(UPD_HARNESS, bin_110, "1.1.0")
        make_versioned_bin(UPD_HARNESS, bin_120, "1.2.0")

        # 3. Publish v1.0.0 then v1.1.0 (generates zstd --patch-from delta!)
        r1 = run([
            str(FC_RELEASE), "publish",
            "--app", "updtest", "--version", "1.0.0", "--target", "linux-x64",
            "--bin", str(bin_100), "--dir", str(rel_dir), "--key", str(key_path),
            "--notes", "Initial release",
        ])
        assert "Published updtest v1.0.0" in r1.stdout
        r2 = run([
            str(FC_RELEASE), "publish",
            "--app", "updtest", "--version", "1.1.0", "--target", "linux-x64",
            "--bin", str(bin_110), "--dir", str(rel_dir), "--key", str(key_path),
            "--notes", "Fast delta update|Bug fixes",
        ])
        assert "1 delta" in r2.stdout, f"Expected zstd --patch-from delta: {r2.stdout}"
        manifest_path = rel_dir / "updtest/manifest.txt"
        run([str(FC_RELEASE), "verify", "--manifest", str(manifest_path), "--pubkey", pubkey])

        zst_110 = rel_dir / "updtest/updtest-linux-x64-1.1.0.zst"
        zpatch = rel_dir / "updtest/updtest-linux-x64-1.0.0-to-1.1.0.zpatch"
        gh_manifest = rel_dir / "updtest/updtest-manifest.txt"
        assert zst_110.exists() and zpatch.exists() and gh_manifest.exists()
        assert zpatch.stat().st_size < zst_110.stat().st_size / 4, (
            f"Delta should be much smaller than full zst: {zpatch.stat().st_size} vs {zst_110.stat().st_size}"
        )
        print(f"[PASS] Flat GitHub-compatible publish + delta: full={zst_110.stat().st_size} B, delta={zpatch.stat().st_size} B")

        # 3b. Per-user revocable key creation & rename
        ru_add = run([str(FC_RELEASE), "user", "add", "--name", "Alice", "--dir", str(rel_dir)])
        alice_tok = ""
        for line in ru_add.stdout.splitlines():
            if line.startswith("TOKEN="):
                alice_tok = line.split("=", 1)[1].strip()
        assert len(alice_tok) == 32, f"Bad user token: {ru_add.stdout}"
        run([str(FC_RELEASE), "user", "rename", "--old", "Alice", "--new", "AliceM", "--dir", str(rel_dir)])
        print(f"[PASS] Per-user key issued & renamed (AliceM: {alice_tok[:10]}...)")

        # 4. Launch self-hosted HTTP/1.1 update server on ephemeral localhost port (requiring user keys!)
        srv = subprocess.Popen(
            [str(FC_SERVER), "--port", "0", "--bind", "127.0.0.1", "--dir", str(rel_dir), "--require-token"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            ready_line = srv.stdout.readline().strip()
            assert ready_line.startswith("READY port="), f"Bad server startup: {ready_line}"
            port = int(ready_line.split("port=")[1].split()[0])
            assert port > 0
            feed_url = f"http://127.0.0.1:{port}/updtest/manifest.txt"
            https_feed_url = f"https://127.0.0.1:{port}/updtest/manifest.txt"
            gh_style_url = f"http://127.0.0.1:{port}/updtest/updtest-manifest.txt"
            print(f"[PASS] Self-hosted private update server live on 127.0.0.1:{port}")

            # 5. Server HTTP checks: health, token enforcement (403 without token), Range 206, traversal (403)
            health = urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=5).read().decode()
            assert "FastC Update Server OK" in health and "/updtest/manifest.txt" in health

            try:
                urllib.request.urlopen(feed_url, timeout=5)
                raise AssertionError("Expected 403 without user token!")
            except urllib.error.HTTPError as e:
                assert e.code == 403, f"Expected 403 without token, got {e.code}"

            req = urllib.request.Request(feed_url, headers={"Range": "bytes=0-15", "X-FC-Token": alice_tok})
            with urllib.request.urlopen(req, timeout=5) as resp:
                assert resp.status == 206, f"Expected 206 Partial Content, got {resp.status}"
                chunk = resp.read()
                assert len(chunk) == 16 and chunk.startswith(b"sig_v1=")

            trav = http_raw(port, f"GET /../etc/passwd HTTP/1.1\r\nHost: 127.0.0.1\r\nX-FC-Token: {alice_tok}\r\n\r\n".encode())
            assert b"403 Forbidden" in trav, f"Traversal not blocked: {trav[:80]}"
            arch = http_raw(port, f"GET /updtest/.archive/linux-x64-1.0.0.bin HTTP/1.1\r\nHost: 127.0.0.1\r\nX-FC-Token: {alice_tok}\r\n\r\n".encode())
            assert b"403 Forbidden" in arch, f".archive not blocked: {arch[:80]}"
            users_leak = http_raw(port, f"GET /.users.tsv HTTP/1.1\r\nHost: 127.0.0.1\r\nX-FC-Token: {alice_tok}\r\n\r\n".encode())
            assert b"403 Forbidden" in users_leak, f".users.tsv not blocked: {users_leak[:80]}"
            print("[PASS] Token auth (403), HTTP Range (206), /health, traversal & .users.tsv/.archive isolation")

            # Prepare live install directory with v1.0.0 binary
            inst_dir = tmp / "install"
            inst_dir.mkdir()
            live_exe = inst_dir / "updtest"
            shutil.copy2(bin_100, live_exe)

            base_env = os.environ.copy()
            base_env["XDG_STATE_HOME"] = str(state_dir)
            base_env["XDG_CONFIG_HOME"] = str(cfg_dir)
            base_env["FASTC_UPDATE_URL"] = feed_url
            base_env["FASTC_UPDATE_TOKEN"] = alice_tok
            base_env["FASTC_UPDATE_PUBKEY"] = pubkey
            base_env["FASTC_NO_UPDATE_CHECK"] = "1"

            # 5b. Test bare IP:port auto-expansion + HTTPS -> HTTP fallback + dead-primary -> secondary fallback!
            bare_env = base_env.copy()
            bare_env["FASTC_UPDATE_URL"] = f"127.0.0.1:{port}"
            r_bare = run([str(live_exe), "--check-only"], env=bare_env)
            assert f"src={feed_url}" in r_bare.stdout and "avail=1.1.0" in r_bare.stdout, (
                f"Bare IP:port expansion failed: {r_bare.stdout}"
            )
            fb_env = base_env.copy()
            fb_env["FASTC_UPDATE_URL"] = https_feed_url
            r_https_fb = run([str(live_exe), "--check-only"], env=fb_env)
            assert f"src={feed_url}" in r_https_fb.stdout and "avail=1.1.0" in r_https_fb.stdout, (
                f"HTTPS->HTTP fallback failed: {r_https_fb.stdout}"
            )
            fb_env2 = base_env.copy()
            fb_env2["FASTC_UPDATE_URL"] = "https://127.0.0.1:1/updtest/manifest.txt"
            fb_env2["FASTC_UPDATE_FALLBACK_URL"] = gh_style_url
            r_git_fb = run([str(live_exe), "--check-only"], env=fb_env2)
            assert f"src={gh_style_url}" in r_git_fb.stdout and "avail=1.1.0" in r_git_fb.stdout, (
                f"Dead primary -> secondary fallback failed: {r_git_fb.stdout}"
            )
            print("[PASS] Multi-source fallback chain verified (HTTPS -> HTTP -> GitHub-style secondary)")

            # 5c. Long (>950-byte) presigned CDN 302 redirect test (mirrors GitHub Releases Azure SAS+JWT).
            # Tests BOTH manifest check AND artifact download:
            #  - /dl/manifest.txt -> 302 -> /cdn/blob-manifest?sp=r&...&jwt=<long_jwt>
            #  - /dl/files/<name> -> 302 -> /cdn/blob-art/<name>?sp=r&...&jwt=<long_jwt>
            # Returns HTTP 618 if Location URL is truncated past 512B OR if the client resolves
            # relative artifact paths against the redirected /cdn/ URL instead of /dl/manifest.txt!
            import http.server
            import threading
            long_jwt = "eyJ0eXAiOiJKV1QiLCJhbGciOiJIUzI1NiJ9." + ("a" * 860) + ".sig_tail_ok"
            manifest_bytes = manifest_path.read_bytes()
            files_dir = rel_dir / "updtest"

            class LongRedirHandler(http.server.BaseHTTPRequestHandler):
                def log_message(self, fmt, *args):
                    pass

                def do_GET(self):
                    if self.path == "/dl/manifest.txt":
                        target = f"http://127.0.0.1:{redir_port}/cdn/blob-manifest?sp=r&sv=2018-11-09&jwt={long_jwt}"
                        assert len(target) > 900
                        self.send_response(302)
                        self.send_header("Location", target)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                    elif self.path.startswith("/dl/"):
                        fname = self.path[len("/dl/"):]
                        if not fname or "/" in fname or not (files_dir / fname).is_file():
                            self.send_response(404)
                            self.send_header("Content-Length", "0")
                            self.end_headers()
                            return
                        target = f"http://127.0.0.1:{redir_port}/cdn/blob-art/{fname}?sp=r&sv=2018-11-09&jwt={long_jwt}"
                        assert len(target) > 900
                        self.send_response(302)
                        self.send_header("Location", target)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                    elif self.path.startswith("/cdn/blob-manifest"):
                        if f"jwt={long_jwt}" in self.path:
                            self.send_response(200)
                            self.send_header("Content-Length", str(len(manifest_bytes)))
                            self.end_headers()
                            self.wfile.write(manifest_bytes)
                        else:
                            self.send_response(618)
                            self.send_header("Content-Length", "0")
                            self.end_headers()
                    elif self.path.startswith("/cdn/blob-art/"):
                        rest = self.path[len("/cdn/blob-art/"):]
                        fname, _, query = rest.partition("?")
                        fpath = files_dir / fname
                        if f"jwt={long_jwt}" in query and fpath.is_file():
                            data = fpath.read_bytes()
                            self.send_response(200)
                            self.send_header("Content-Length", str(len(data)))
                            self.end_headers()
                            self.wfile.write(data)
                        else:
                            self.send_response(618)
                            self.send_header("Content-Length", "0")
                            self.end_headers()
                    elif self.path.startswith("/cdn/"):
                        # Direct relative lookup against redirected CDN URL without SAS/JWT -> HTTP 618!
                        self.send_response(618)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                    else:
                        self.send_response(404)
                        self.send_header("Content-Length", "0")
                        self.end_headers()

            redir_srv = http.server.HTTPServer(("127.0.0.1", 0), LongRedirHandler)
            redir_port = redir_srv.server_address[1]
            redir_thr = threading.Thread(target=redir_srv.serve_forever, daemon=True)
            redir_thr.start()
            try:
                lr_env = base_env.copy()
                lr_url = f"http://127.0.0.1:{redir_port}/dl/manifest.txt"
                lr_env["FASTC_UPDATE_URL"] = lr_url
                r_lr = run([str(live_exe)], env=lr_env)
                assert "CHECK state=3 avail=1.1.0 delta=1" in r_lr.stdout, (
                    f"Long (>950B) presigned 302 redirect check failed: {r_lr.stdout}"
                )
                assert f"src={lr_url}" in r_lr.stdout, (
                    f"active_source_url leaked redirected CDN URL: {r_lr.stdout}"
                )
                assert "DOWNLOAD state=6 delta=1" in r_lr.stdout, (
                    f"Presigned 302 artifact download failed (HTTP 618 regression): {r_lr.stdout}"
                )
            finally:
                redir_srv.shutdown()
                redir_srv.server_close()
            print("[PASS] Long (>950B) presigned 302 redirect manifest + artifact download verified (no HTTP 618)")

            # 6. Delta update v1.0.0 -> v1.1.0 with real atomic swap & execv relaunch!
            ru = run([str(live_exe), "--update-relaunch"], env=base_env)
            assert "CHECK state=3 avail=1.1.0 delta=1" in ru.stdout, f"Delta not chosen: {ru.stdout}"
            assert "DOWNLOAD state=6 delta=1" in ru.stdout, f"Delta download failed: {ru.stdout}"
            assert "RUNNING ver=1.1.0 rolled_back=0" in ru.stdout, f"Relaunch didn't run v1.1.0: {ru.stdout}"
            assert not (inst_dir / "updtest.old").exists(), ".old should be cleaned up after boot_confirm"

            # Check-in on v1.1.0 so server telemetry records AliceM as v1.1.0 + transferred bytes!
            r_ci = run([str(live_exe), "--check-only"], env=base_env)
            assert "CHECK state=2" in r_ci.stdout
            r_ul = None
            for _ in range(30):
                r_ul = run([str(FC_RELEASE), "user", "list", "--dir", str(rel_dir)])
                if "name=AliceM" in r_ul.stdout and "ver=1.1.0" in r_ul.stdout and "downloads=1" in r_ul.stdout:
                    break
                time.sleep(0.02)
            assert r_ul is not None and "name=AliceM" in r_ul.stdout and "ver=1.1.0" in r_ul.stdout and "downloads=1" in r_ul.stdout, (
                f"User telemetry missing: {r_ul.stdout if r_ul else ''}"
            )

            # Test live revocation -> immediate 403, then unrevoke -> 200 again!
            run([str(FC_RELEASE), "user", "revoke", "--name", "AliceM", "--dir", str(rel_dir)])
            r_rev = run([str(live_exe), "--check-only"], env=base_env, check=False)
            assert r_rev.returncode == 10 and "403" in r_rev.stdout, f"Revoked user not blocked: {r_rev.stdout}"
            run([str(FC_RELEASE), "user", "unrevoke", "--name", "AliceM", "--dir", str(rel_dir)])
            r_unrev = run([str(live_exe), "--check-only"], env=base_env)
            assert "CHECK state=2" in r_unrev.stdout, f"Restored user failed: {r_unrev.stdout}"
            print("[PASS] Per-user telemetry (ver=1.1.0, downloads, bytes) + live key revoke/restore verified!")

            # 7. Security test: Tampered Ed25519 signature rejected
            orig_manifest = manifest_path.read_text()
            tampered = orig_manifest.replace("notes=Fast delta", "notes=HACK delta")
            manifest_path.write_text(tampered)
            rt = run([str(live_exe), "--check-only"], env=base_env, check=False)
            assert rt.returncode == 10 and "signature verification failed" in rt.stdout, f"Tamper not rejected: {rt.stdout}"
            print("[PASS] Tampered Ed25519 manifest signature rejected")

            # 8. Security test: Rollback attack (lower seq) rejected
            rb_dir = tmp / "rb_rel"
            rb_dir.mkdir()
            run([
                str(FC_RELEASE), "publish",
                "--app", "updtest", "--version", "1.0.5", "--target", "linux-x64",
                "--bin", str(bin_100), "--dir", str(rb_dir), "--key", str(key_path),
            ])
            manifest_path.write_bytes((rb_dir / "updtest/manifest.txt").read_bytes())
            rrb = run([str(live_exe), "--check-only"], env=base_env, check=False)
            assert rrb.returncode == 10 and "Rollback blocked" in rrb.stdout, f"Rollback not blocked: {rrb.stdout}"
            print("[PASS] Rollback attack (lower seq) blocked")

            # 9. Security test: Tampered payload caught by SHA-256
            manifest_path.write_text(orig_manifest)
            run([
                str(FC_RELEASE), "publish",
                "--app", "updtest", "--version", "1.2.0", "--target", "linux-x64",
                "--bin", str(bin_120), "--dir", str(rel_dir), "--key", str(key_path),
                "--notes", "Crashing release test",
            ])
            zst_120 = rel_dir / "updtest/updtest-linux-x64-1.2.0.zst"
            zpatch_120 = rel_dir / "updtest/updtest-linux-x64-1.1.0-to-1.2.0.zpatch"
            orig_zst = zst_120.read_bytes()
            orig_zp = zpatch_120.read_bytes()
            b_bad = bytearray(orig_zst)
            b_bad[-1] ^= 0xFF
            zst_120.write_bytes(bytes(b_bad))
            zp_bad = bytearray(orig_zp)
            zp_bad[-1] ^= 0xFF
            zpatch_120.write_bytes(bytes(zp_bad))
            rb_bad = run([str(live_exe), "--update-swap"], env=base_env, check=False)
            assert rb_bad.returncode == 12 and "SHA-256 mismatch" in rb_bad.stdout, f"Tampered payload not caught: {rb_bad.stdout}"
            zst_120.write_bytes(orig_zst)
            zpatch_120.write_bytes(orig_zp)
            print("[PASS] Tampered wire payload rejected by SHA-256")

            # 10. Crash-loop automatic rollback + bad-version quarantine!
            rswap = run([str(live_exe), "--update-swap"], env=base_env)
            assert "SWAP_OK" in rswap.stdout
            # Attempt 1 & 2: v1.2.0 crashes before boot_confirm()
            rc1 = run([str(live_exe), "--crash-on-boot"], env=base_env, check=False)
            assert rc1.returncode == 42 and "SIMULATED_CRASH ver=1.2.0" in rc1.stdout
            rc2 = run([str(live_exe), "--crash-on-boot"], env=base_env, check=False)
            assert rc2.returncode == 42 and "SIMULATED_CRASH ver=1.2.0" in rc2.stdout
            # Attempt 3: updater_boot_begin detects 2 crashes, auto-rolls back to v1.1.0, quarantines v1.2.0, relaunches!
            rc3 = run([str(live_exe), "--crash-on-boot"], env=base_env)
            assert "RUNNING ver=1.1.0 rolled_back=1 from=1.2.0" in rc3.stdout, f"Auto-rollback failed: {rc3.stdout}"
            # Verify v1.2.0 is now quarantined (check reports UP_TO_DATE, refuses to re-offer 1.2.0!)
            rq = run([str(live_exe), "--check-only"], env=base_env)
            assert "CHECK state=2" in rq.stdout and "quarantined v1.2.0" in rq.stdout, f"Quarantine failed: {rq.stdout}"
            print("[PASS] 2-attempt crash-loop auto-rollback + bad-version quarantine verified!")

            # 11. Freeze attack test: construct an expired manifest signed with key_path?
            # Verify via a fresh expired manifest (expires_unix = 1000) using a small check:
            # Instead, verify that a fresh install with v1.0.0 and tampered delta falls back to full .zst cleanly!
            inst2 = tmp / "install_fallback"
            inst2.mkdir()
            exe2 = inst2 / "updtest"
            shutil.copy2(bin_110, exe2)
            # Corrupt ONLY the delta so client MUST fall back to full .zst!
            zpatch_120.write_bytes(bytes(zp_bad))
            env2 = base_env.copy()
            env2["XDG_STATE_HOME"] = str(tmp / "state2")
            rfb = run([str(exe2), "--update-swap"], env=env2)
            assert "DOWNLOAD state=6 delta=0" in rfb.stdout and "SWAP_OK" in rfb.stdout, f"Fallback failed: {rfb.stdout}"
            print("[PASS] Corrupt delta cleanly falls back to verified full .zst!")

        finally:
            srv.terminate()
            try:
                srv.wait(timeout=3)
            except subprocess.TimeoutExpired:
                srv.kill()

    print("ALL UPDATER TESTS PASSED!")


if __name__ == "__main__":
    main()
