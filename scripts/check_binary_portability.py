#!/usr/bin/env python3
"""Verify Linux ELF (DT_NEEDED + GLIBC ceiling) and Win64 PE (DLL imports + .rsrc + hardening) portability."""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ALLOWED_LINUX_DT_NEEDED = {
    "libc.so.6",
    "libm.so.6",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
}

FORBIDDEN_LINUX_SYMS = {"statx", "memfd_create"}
FORBIDDEN_WIN_DLLS = {"d3d11.dll", "dxgi.dll", "d3dcompiler_47.dll"}
FORBIDDEN_WIN_SYMS = {"D3D11CreateDeviceAndSwapChain", "SetProcessDPIAware"}


def parse_ver(s: str) -> tuple[int, ...]:
    return tuple(int(x) for x in s.split("."))


def check_elf(path: Path, max_glibc: str | None) -> list[str]:
    errs: list[str] = []
    if not path.exists():
        return [f"ELF binary not found: {path}"]

    dyn = subprocess.check_output(["readelf", "-d", str(path)], text=True)
    needed = re.findall(r"\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]", dyn)
    disallowed = [lib for lib in needed if lib not in ALLOWED_LINUX_DT_NEEDED]
    if disallowed:
        errs.append(f"{path}: unexpected DT_NEEDED libraries: {disallowed} (allowed: {sorted(ALLOWED_LINUX_DT_NEEDED)})")

    syms = subprocess.check_output(["objdump", "-T", str(path)], text=True)
    for line in syms.splitlines():
        parts = line.split()
        if not parts:
            continue
        sym_name = parts[-1]
        if sym_name in FORBIDDEN_LINUX_SYMS:
            errs.append(f"{path}: forbidden glibc wrapper symbol bound: {sym_name}")

    glibc_vers = sorted(set(re.findall(r"GLIBC_([0-9]+(?:\.[0-9]+)+)", syms)), key=parse_ver)
    max_found = glibc_vers[-1] if glibc_vers else "none"
    if max_glibc:
        cap = parse_ver(max_glibc)
        too_new = [v for v in glibc_vers if parse_ver(v) > cap]
        if too_new:
            offenders = []
            for line in syms.splitlines():
                for v in too_new:
                    if f"GLIBC_{v}" in line:
                        offenders.append(f"{line.split()[-1]}@GLIBC_{v}")
            errs.append(f"{path}: requires GLIBC > {max_glibc}: {too_new} ({', '.join(offenders[:12])})")

    if not errs:
        print(f"[PORTABILITY OK] ELF {path.name}: DT_NEEDED={needed}, max_glibc={max_found}")
    return errs


def check_pe(path: Path, require_rsrc: bool) -> list[str]:
    errs: list[str] = []
    if not path.exists():
        return [f"PE binary not found: {path}"]

    objdump = "x86_64-w64-mingw32-objdump"
    hdrs = subprocess.check_output([objdump, "-h", str(path)], text=True)
    if require_rsrc and ".rsrc" not in hdrs:
        errs.append(f"{path}: missing PE .rsrc section (icon/VERSIONINFO/manifest)")

    pe = subprocess.check_output([objdump, "-p", str(path)], text=True)
    dlls = re.findall(r"DLL Name:\s+(\S+)", pe)
    bad_dlls = [d for d in dlls if d.lower() in FORBIDDEN_WIN_DLLS]
    if bad_dlls:
        errs.append(f"{path}: forbidden static DLL imports: {bad_dlls}")

    for sym in FORBIDDEN_WIN_SYMS:
        if re.search(rf"\b{re.escape(sym)}\b", pe):
            errs.append(f"{path}: forbidden static Win32 import: {sym}")

    m_dc = re.search(r"DllCharacteristics\s+([0-9a-fA-F]+)", pe)
    if m_dc:
        dc = int(m_dc.group(1), 16)
        required_flags = {
            0x0020: "HIGH_ENTROPY_VA",
            0x0040: "DYNAMIC_BASE",
            0x0100: "NX_COMPAT",
            0x8000: "TERMINAL_SERVICE_AWARE",
        }
        missing = [name for bit, name in required_flags.items() if (dc & bit) == 0]
        if missing:
            errs.append(f"{path}: missing PE hardening DllCharacteristics: {missing} (0x{dc:04x})")
    else:
        errs.append(f"{path}: could not parse DllCharacteristics")

    if not errs:
        print(f"[PORTABILITY OK] PE {path.name}: DLLs={dlls}, .rsrc={'yes' if '.rsrc' in hdrs else 'no'}")
    return errs


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify FastC Linux ELF & Win64 PE portability invariants")
    ap.add_argument("--elf", type=Path, help="Linux ELF standalone binary to inspect")
    ap.add_argument("--max-glibc", default="", help="Maximum allowed GLIBC version (e.g. 2.17)")
    ap.add_argument("--pe", type=Path, help="Win64 PE standalone binary to inspect")
    ap.add_argument("--no-rsrc", action="store_true", help="Do not require .rsrc section on PE")
    args = ap.parse_args()

    errs: list[str] = []
    if args.elf:
        errs.extend(check_elf(args.elf, args.max_glibc or None))
    if args.pe:
        errs.extend(check_pe(args.pe, require_rsrc=not args.no_rsrc))
    if not args.elf and not args.pe:
        ap.error("specify --elf and/or --pe")

    if errs:
        for e in errs:
            print(f"[PORTABILITY FAIL] {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
