#!/usr/bin/env python3
"""Per-applet monorepo release orchestrator for FastC.

Reads declarative `apps/<name>/app.conf` manifests to:
  1. Discover opt-in releasable apps (`release = true`) whose `version` does
     not yet have a `<app>-v<version>` git tag (`--list-due`).
  2. Build configured targets (`linux-x64`, `win-x64`, `wasm`) via CMake
     presets with baked updater URL & Ed25519 public key.
  3. Pull previous `<app>-latest` assets (when present) to seed `.archive/`
     and monotonic `seq`, then sign `.zst` + `zstd --patch-from` deltas with
     `bin/fc_release`.
  4. Publish both an immutable `<app>-v<version>` GitHub Release and a rolling
     `<app>-latest` channel release so each applet has an independent,
     zero-rate-limit manifest URL in a single monorepo.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import zipfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]


def parse_app_conf(conf_path: Path) -> dict:
    app_name = conf_path.parent.name
    info = {
        "app": app_name,
        "name": app_name,
        "category": "app",
        "version": "0.1.0",
        "release": False,
        "targets": [],
        "services": [],
        "test": [],
        "description": "",
        "update_pubkey": "",
    }
    for raw in conf_path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip().lower()
        v = v.strip()
        if k == "release":
            info["release"] = v.lower() in ("true", "1", "yes", "on")
        elif k in ("targets", "services", "test"):
            info[k] = [x.strip() for x in v.split(",") if x.strip()]
        elif k in info:
            info[k] = v
    return info


def discover_apps() -> list[dict]:
    apps = []
    for conf in sorted((ROOT / "apps").glob("*/app.conf")):
        apps.append(parse_app_conf(conf))
    return apps


def git_tag_exists(tag: str) -> bool:
    res = subprocess.run(
        ["git", "rev-parse", "-q", "--verify", f"refs/tags/{tag}"],
        cwd=ROOT,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    return res.returncode == 0


def run(cmd: list[str], env=None, check: bool = True):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=ROOT, env=env, check=check)


def read_pubkey_from_keyfile(key_path: Path) -> str:
    for line in key_path.read_text(encoding="utf-8").splitlines():
        if line.startswith("public="):
            pub = line.split("=", 1)[1].strip()
            if len(pub) == 64:
                return pub
    raise RuntimeError(f"Could not find 64-hex public= key in {key_path}")


def seed_previous_channel(repo: str, app: str, rel_dir: Path, pubkey: str):
    """Download prior <app>-latest manifest & .zst archives so deltas and seq continue cleanly."""
    app_dir = rel_dir / app
    archive_dir = app_dir / ".archive"
    app_dir.mkdir(parents=True, exist_ok=True)
    archive_dir.mkdir(parents=True, exist_ok=True)

    base_url = f"https://github.com/{repo}/releases/download/{app}-latest"
    manifest_url = f"{base_url}/{app}-manifest.txt"
    manifest = app_dir / f"{app}-manifest.txt"
    with urllib.request.urlopen(manifest_url, timeout=20) as resp:
        manifest.write_bytes(resp.read())
    run([str(ROOT / "bin" / "fc_release"), "verify", "--manifest", str(manifest), "--pubkey", pubkey])
    manifest_txt = manifest.read_text(encoding="utf-8")
    shutil.copyfile(manifest, app_dir / "manifest.txt")

    # Parse version and [target.<plat>] url= entries to hydrate .archive/<plat>-<ver>.bin.
    prev_ver = ""
    cur_target = ""
    for raw in manifest_txt.splitlines():
        line = raw.strip()
        if line.startswith("version="):
            prev_ver = line.split("=", 1)[1].strip()
        elif line.startswith("[target.") and line.endswith("]"):
            cur_target = line[len("[target."):-1].strip()
        elif line.startswith("["):
            cur_target = ""
        elif cur_target and line.startswith("url=") and prev_ver:
            fname = Path(line.split("=", 1)[1].strip()).name
            zst_dst = app_dir / fname
            urllib.request.urlretrieve(f"{base_url}/{fname}", zst_dst)
            arch_out = archive_dir / f"{cur_target}-{prev_ver}.bin"
            run(["zstd", "-d", "-q", "-f", str(zst_dst), "-o", str(arch_out)])
            zst_dst.unlink()
        elif cur_target and line.startswith("raw_sha256="):
            if hashlib.sha256(arch_out.read_bytes()).hexdigest() != line.split("=", 1)[1]:
                raise RuntimeError(f"Wrong patch base for {cur_target}")
    return prev_ver


def build_linux_in_container(container: str, app: str, version: str,
                             update_url: str, fallback_url: str, pubkey: str) -> Path:
    build_dir = ROOT / "build" / "linux-glibc217"
    build_dir.mkdir(parents=True, exist_ok=True)
    (ROOT / "bin").mkdir(parents=True, exist_ok=True)
    uid = os.getuid()
    gid = os.getgid()
    cmd = [
        "docker", "run", "--rm",
        "--user", f"{uid}:{gid}",
        "-v", f"{ROOT}:/work",
        "-w", "/work",
    ]
    for sub in ("X11", "GL", "KHR", "freetype2"):
        host_inc = Path("/usr/include") / sub
        if host_inc.is_dir():
            cmd.extend(["-v", f"{host_inc}:/ext_inc/{sub}:ro"])
    cmake_args = [
        "cmake", "-S", ".", "-B", "build/linux-glibc217", "-G", "Unix Makefiles",
        "-DCMAKE_C_COMPILER=gcc",
        "-DFASTC_EXTRA_INC=/ext_inc",
        f"-DFASTC_APP_VERSION={version}",
        f"-DFASTC_UPDATE_URL={update_url}",
        f"-DFASTC_UPDATE_FALLBACK_URL={fallback_url}",
        f"-DFASTC_UPDATE_PUBKEY={pubkey}",
    ]
    build_cmd = " ".join(subprocess.list2cmdline([a]) for a in cmake_args)
    build_cmd += f" && cmake --build build/linux-glibc217 --target app_{app} -j{os.cpu_count() or 4}"
    cmd.extend([container, "bash", "-ec", build_cmd])
    run(cmd)
    out_path = ROOT / "bin" / app
    run([sys.executable, str(ROOT / "scripts" / "check_binary_portability.py"),
         "--elf", str(out_path), "--max-glibc", "2.17"])
    return out_path


def build_targets(info: dict, update_url: str, fallback_url: str, pubkey: str) -> dict[str, Path]:
    app = info["app"]
    version = info["version"]
    targets = info["targets"]
    built: dict[str, Path] = {}
    linux_container = os.environ.get("FASTC_LINUX_CONTAINER", "").strip()

    native_preset = "native" if shutil.which("clang") else "native-cc"
    ccache_defs = ["-DCMAKE_C_COMPILER_LAUNCHER=ccache"] if shutil.which("ccache") else []
    cmake_defs = [
        f"-DFASTC_APP_VERSION={version}",
        f"-DFASTC_UPDATE_URL={update_url}",
        f"-DFASTC_UPDATE_FALLBACK_URL={fallback_url}",
        f"-DFASTC_UPDATE_PUBKEY={pubkey}",
        *ccache_defs,
    ]

    # Always ensure native fc_release (and fastc for app tests) exist.
    run(["cmake", "--preset", native_preset, *cmake_defs])
    native_targets = ["fc_release"]
    if "linux-x64" in targets and not linux_container:
        native_targets.append(f"app_{app}")
    if any(t.startswith("test-musicplayer") for t in info["test"]):
        native_targets.extend(["fc_pcm", "fc_standalone_test", "fc_scenarios", "library-test", "metadata-test"])
    for test_name in info["test"]:
        if test_name == "test-recovery" or test_name.startswith(("test-musicplayer", "test-project", "test-plugins")):
            tgt = "fastc"
        else:
            tgt = "build_tests"
        if tgt not in native_targets:
            native_targets.append(tgt)
    run(["cmake", "--build", "build/native", "--target", *native_targets, f"-j{os.cpu_count() or 4}"])

    if "linux-x64" in targets:
        if linux_container:
            built["linux-x64"] = build_linux_in_container(
                linux_container, app, version, update_url, fallback_url, pubkey
            )
        else:
            out_path = ROOT / "bin" / app
            run([sys.executable, str(ROOT / "scripts" / "check_binary_portability.py"),
                 "--elf", str(out_path)])
            built["linux-x64"] = out_path

    if "win-x64" in targets:
        run(["cmake", "--preset", "win64", *cmake_defs])
        run(["cmake", "--build", "build/win64", "--target", f"app_{app}", f"-j{os.cpu_count() or 4}"])
        exe_path = ROOT / "bin" / f"{app}.exe"
        if shutil.which("x86_64-w64-mingw32-objdump"):
            pe_args = [sys.executable, str(ROOT / "scripts" / "check_binary_portability.py"), "--pe", str(exe_path)]
            if not (ROOT / "apps" / app / "icon.rc").exists():
                pe_args.append("--no-rsrc")
            run(pe_args)
        built["win-x64"] = exe_path

    if "wasm" in targets:
        run(["cmake", "--preset", "wasm32", *ccache_defs])
        run(["cmake", "--build", "build/wasm32", "--target", f"app_{app}", f"-j{os.cpu_count() or 4}"])
        built["wasm"] = ROOT / "bin" / f"{app}.wasm"

    # Run app-declared CTest targets (including sharded suites like test-musicplayer-*) in parallel.
    for test_name in info["test"]:
        run(["ctest", "--preset", "native", "--output-on-failure", "--no-tests=error", "-R", f"^{re.escape(test_name)}(-|$)", f"-j{os.cpu_count() or 4}"])

    return built


def publish_github(repo: str, info: dict, staging_app_dir: Path, extra_raw_files: list[Path], signed: bool):
    app = info["app"]
    ver = info["version"]
    tag = f"{app}-v{ver}"
    channel_tag = f"{app}-latest"

    # Collect updater channel assets (signed manifest + compressed/delta payloads) for <app>-latest,
    # and keep the human-facing <app>-v<version> release strictly clean with version-free binaries.
    channel_assets = sorted(
        p for p in staging_app_dir.iterdir()
        if p.is_file() and not p.name.startswith(".")
    )
    version_assets = [p for p in extra_raw_files if p.exists()]
    if not version_assets:
        version_assets = list(channel_assets)

    sha_lines = []
    for p in version_assets:
        h = hashlib.sha256(p.read_bytes()).hexdigest()
        sha_lines.append(f"- `{p.name}` — `{h}`")
    sha_block = ("\n### SHA-256\n" + "\n".join(sha_lines) + "\n") if sha_lines else ""

    notes = (
        f"## {info['name']} v{ver}\n\n"
        f"{info['description']}\n\n"
        f"- **Auto-Update Manifest:** `https://github.com/{repo}/releases/download/{channel_tag}/{app}-manifest.txt`\n"
        f"- **Signed:** {'Ed25519 verified' if signed else 'Unsigned (configure FC_UPDATE_SIGNING_KEY secret to enable signed auto-updates)'}\n"
        f"{sha_block}"
    )

    # 1. Create or update immutable versioned release (<app>-v<version>)
    exists = subprocess.run(
        ["gh", "release", "view", tag, "--repo", repo],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    ).returncode == 0
    if exists:
        run(["gh", "release", "upload", tag, "--repo", repo, "--clobber", *[str(p) for p in version_assets]])
    else:
        run([
            "gh", "release", "create", tag,
            "--repo", repo,
            "--title", f"{info['name']} v{ver}",
            "--notes", notes,
            *[str(p) for p in version_assets],
        ])

    # 2. Create or update rolling per-app channel (<app>-latest) for the auto-updater
    if channel_assets:
        ch_exists = subprocess.run(
            ["gh", "release", "view", channel_tag, "--repo", repo],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        ).returncode == 0
        if ch_exists:
            # Do not advertise downloads until all payloads exist.
            for manifests in (False, True):
                batch = [str(p) for p in channel_assets if (p.suffix == ".txt") == manifests]
                if batch:
                    run(["gh", "release", "upload", channel_tag, "--repo", repo, "--clobber", *batch])
            run([
                "gh", "release", "edit", channel_tag,
                "--repo", repo,
                "--title", f"{info['name']} (Latest Channel — v{ver})",
                "--notes", notes,
                "--latest=false",
            ])
        else:
            run([
                "gh", "release", "create", channel_tag,
                "--repo", repo,
                "--title", f"{info['name']} (Latest Channel — v{ver})",
                "--notes", notes,
                "--prerelease",
                "--latest=false",
                *[str(p) for p in channel_assets],
            ])


def main() -> int:
    ap = argparse.ArgumentParser(description="FastC per-applet monorepo release tool")
    ap.add_argument("--list-due", action="store_true", help="Print JSON list of releasable apps missing a git tag")
    ap.add_argument("--list-all", action="store_true", help="Print JSON list of all opt-in releasable apps")
    ap.add_argument("--publish", action="store_true", help="Build, sign, and publish one app")
    ap.add_argument("--app", default="", help="App directory name under apps/")
    ap.add_argument("--repo", default=os.environ.get("GITHUB_REPOSITORY", ""), help="GitHub owner/repo")
    ap.add_argument("--key", default="", help="Path to Ed25519 signing key file (optional)")
    ap.add_argument("--primary-url", default="", help="Optional self-hosted primary manifest URL")
    ap.add_argument("--dry-run", action="store_true", help="Build and sign locally without calling gh")
    args = ap.parse_args()

    apps = discover_apps()

    if args.list_all:
        print(json.dumps([a["app"] for a in apps if a["release"]]))
        return 0

    if args.list_due:
        due = []
        for a in apps:
            if not a["release"]:
                continue
            tag = f"{a['app']}-v{a['version']}"
            if not git_tag_exists(tag):
                due.append(a["app"])
        print(json.dumps(due))
        return 0

    if args.publish:
        if not args.app:
            print("ERR --app is required with --publish", file=sys.stderr)
            return 2
        matches = [a for a in apps if a["app"] == args.app]
        if not matches:
            print(f"ERR apps/{args.app}/app.conf not found", file=sys.stderr)
            return 2
        info = matches[0]
        if not info["release"]:
            print(f"SKIP {args.app}: release=false in apps/{args.app}/app.conf")
            return 0

        repo = args.repo or "owner/repo"
        github_manifest_url = f"https://github.com/{repo}/releases/download/{args.app}-latest/{args.app}-manifest.txt"
        # Always bake GitHub Releases as the built-in default fallback so users can leave the
        # override address blank (using GitHub automatically) or enter a custom server override.
        update_url = args.primary_url or ""
        fallback_url = github_manifest_url

        key_path = Path(args.key) if args.key else None
        pubkey = read_pubkey_from_keyfile(key_path) if (key_path and key_path.exists()) else ""

        if not args.dry_run and args.app == "musicplayer":
            if not pubkey or pubkey != info["update_pubkey"]:
                raise RuntimeError("Music Player requires the existing updater signing key")

        built = build_targets(info, update_url, fallback_url, pubkey)

        with tempfile.TemporaryDirectory(prefix=f"fc-rel-{args.app}-") as tmp:
            rel_dir = Path(tmp) / "releases"
            rel_dir.mkdir()
            if not args.dry_run and args.repo and pubkey:
                previous = seed_previous_channel(args.repo, args.app, rel_dir, pubkey)
                if tuple(map(int, previous.split("."))) >= tuple(map(int, info["version"].split("."))):
                    raise RuntimeError("Release version must advance the update channel")

            staging_app_dir = rel_dir / args.app
            staging_app_dir.mkdir(parents=True, exist_ok=True)
            signed = False

            if key_path and key_path.exists():
                notes = f"{info['name']} v{info['version']} — {info['description']}"
                for plat in ("linux-x64", "win-x64"):
                    if plat not in built:
                        continue
                    run([
                        str(ROOT / "bin" / "fc_release"),
                        "publish",
                        "--app", args.app,
                        "--version", info["version"],
                        "--target", plat,
                        "--bin", str(built[plat]),
                        "--dir", str(rel_dir),
                        "--key", str(key_path),
                        "--notes", notes,
                    ])
                run([
                    str(ROOT / "bin" / "fc_release"),
                    "verify",
                    "--manifest", str(staging_app_dir / f"{args.app}-manifest.txt"),
                    "--pubkey", pubkey,
                ])
                signed = True

            # Package versioned, platform-tagged archives wrapping clean binary filenames
            # (e.g. musicplayer-0.2.5-win-x64.zip -> musicplayer.exe,
            #       musicplayer-0.2.5-linux-x64.tar.gz -> musicplayer with +x preserved).
            # Updater .zst/.zpatch/manifest internals stay exclusively on the <app>-latest channel.
            ver = info["version"]
            extra_raw = []
            pkg_dir = Path(tmp) / "pkg"
            pkg_dir.mkdir()
            for plat, path in built.items():
                if not path.exists():
                    continue
                if plat.startswith("win-"):
                    arc_path = pkg_dir / f"{args.app}-{ver}-{plat}.zip"
                    inner_name = f"{args.app}.exe"
                    with zipfile.ZipFile(arc_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
                        zf.write(path, arcname=inner_name)
                    extra_raw.append(arc_path)
                elif plat.startswith(("linux-", "freebsd-")):
                    arc_path = pkg_dir / f"{args.app}-{ver}-{plat}.tar.gz"
                    with tarfile.open(arc_path, "w:gz", compresslevel=9) as tf:
                        ti = tf.gettarinfo(str(path), arcname=args.app)
                        ti.mode = 0o755
                        ti.uid = 0
                        ti.gid = 0
                        ti.uname = ""
                        ti.gname = ""
                        with open(path, "rb") as fp:
                            tf.addfile(ti, fp)
                    extra_raw.append(arc_path)
                elif plat == "wasm":
                    arc_path = pkg_dir / f"{args.app}-{ver}-wasm.zip"
                    with zipfile.ZipFile(arc_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
                        zf.write(path, arcname=f"{args.app}.wasm")
                    extra_raw.append(arc_path)
                else:
                    dst = pkg_dir / f"{args.app}-{ver}-{plat}"
                    shutil.copy2(path, dst)
                    extra_raw.append(dst)

            if args.dry_run:
                print(f"[dry-run] Ready to publish {args.app} v{info['version']} (signed={signed}):")
                for p in sorted(staging_app_dir.iterdir()):
                    if p.is_file():
                        print(f"  channel: {p.name} ({p.stat().st_size} B)")
                for p in extra_raw:
                    print(f"  release: {p.name} ({p.stat().st_size} B)")
            else:
                if not args.repo:
                    print("ERR --repo (or GITHUB_REPOSITORY) required when not in --dry-run", file=sys.stderr)
                    return 2
                publish_github(args.repo, info, staging_app_dir, extra_raw, signed)
        return 0

    ap.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
