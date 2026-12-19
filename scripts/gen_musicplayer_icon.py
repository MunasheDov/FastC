#!/usr/bin/env python3
"""Generate crisp multi-resolution Music Player icon (.ico for Win32 + ARGB header for X11).
Zero external dependencies (uses Python stdlib math/struct/zlib only)."""

import math
import os
import struct
import zlib


def clamp(v, lo, hi):
    return lo if v < lo else (hi if v > hi else v)


def smoothstep(e0, e1, x):
    t = clamp((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def sd_round_box(px, py, bx, by, r):
    qx = abs(px) - bx + r
    qy = abs(py) - by + r
    return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r


def sd_segment(px, py, ax, ay, bx, by):
    pax, pay = px - ax, py - ay
    bax, bay = bx - ax, by - ay
    denom = bax * bax + bay * bay
    h = clamp((pax * bax + pay * bay) / denom, 0.0, 1.0) if denom > 0.0 else 0.0
    return math.hypot(pax - bax * h, pay - bay * h)


def sd_triangle(px, py, ax, ay, bx, by, cx, cy):
    e0x, e0y = bx - ax, by - ay
    e1x, e1y = cx - bx, cy - by
    e2x, e2y = ax - cx, ay - cy
    v0x, v0y = px - ax, py - ay
    v1x, v1y = px - bx, py - by
    v2x, v2y = px - cx, py - cy
    pq0x = v0x - e0x * clamp((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y), 0.0, 1.0)
    pq0y = v0y - e0y * clamp((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y), 0.0, 1.0)
    pq1x = v1x - e1x * clamp((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y), 0.0, 1.0)
    pq1y = v1y - e1y * clamp((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y), 0.0, 1.0)
    pq2x = v2x - e2x * clamp((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y), 0.0, 1.0)
    pq2y = v2y - e2y * clamp((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y), 0.0, 1.0)
    s = 1.0 if (e0x * e2y - e0y * e2x) >= 0.0 else -1.0
    d0 = (pq0x * pq0x + pq0y * pq0y, s * (v0x * e0y - v0y * e0x))
    d1 = (pq1x * pq1x + pq1y * pq1y, s * (v1x * e1y - v1y * e1x))
    d2 = (pq2x * pq2x + pq2y * pq2y, s * (v2x * e2y - v2y * e2x))
    d_sq = min(d0[0], d1[0], d2[0])
    d_sgn = min(d0[1], d1[1], d2[1])
    return -math.sqrt(d_sq) if d_sgn > 0.0 else math.sqrt(d_sq)


def blend(dst, src_rgb, a):
    if a <= 0.0:
        return dst
    inv = 1.0 - a
    return (
        dst[0] * inv + src_rgb[0] * a,
        dst[1] * inv + src_rgb[1] * a,
        dst[2] * inv + src_rgb[2] * a,
    )


def sample_pixel(u, v, px_size):
    """u, v in [-1, 1]; returns (r, g, b, a) in 0..1."""
    aa = 1.6 / px_size
    tile_d = sd_round_box(u, v, 0.90, 0.90, 0.24)
    tile_a = 1.0 - smoothstep(-aa, aa, tile_d)
    if tile_a <= 0.0:
        return (0.0, 0.0, 0.0, 0.0)

    # Subtle dark slate gradient matching FastC's Oklab chrome
    grad = clamp((v + 0.90) / 1.80, 0.0, 1.0)
    bg = (
        0.135 - 0.030 * grad,
        0.158 - 0.032 * grad,
        0.205 - 0.035 * grad,
    )

    # Subtle radial emerald glow behind play glyph
    glow = math.exp(-((u + 0.06) ** 2 + v * v) * 2.6)
    bg = blend(bg, (0.12, 0.36, 0.32), glow * 0.38)

    # Crisp 1px-equivalent hairline border around tile
    rim_w = max(0.045, 2.2 / px_size)
    rim_a = (1.0 - smoothstep(-aa, aa, abs(tile_d + rim_w * 0.5) - rim_w * 0.5)) * 0.85
    col = blend(bg, (0.31, 0.38, 0.49), rim_a)

    # Crisp play triangle (optically centered slightly left)
    tri_d = sd_triangle(u, v, -0.44, -0.44, -0.44, 0.44, 0.24, 0.0) - 0.045
    tri_a = 1.0 - smoothstep(-aa, aa, tri_d)
    tri_grad = clamp((u + 0.48) / 0.78, 0.0, 1.0)
    tri_col = (
        0.44 + 0.14 * tri_grad,
        0.92 - 0.06 * tri_grad,
        0.76 + 0.14 * tri_grad,
    )
    col = blend(col, tri_col, tri_a)

    # Two crisp Tufte equalizer / acoustic bars on the right
    bar1_d = sd_round_box(u - 0.40, v, 0.065, 0.25, 0.03)
    bar2_d = sd_round_box(u - 0.60, v, 0.065, 0.38, 0.03)
    bar1_a = 1.0 - smoothstep(-aa, aa, bar1_d)
    bar2_a = 1.0 - smoothstep(-aa, aa, bar2_d)
    col = blend(col, (0.48, 0.84, 0.96), bar1_a * 0.92)
    col = blend(col, (0.64, 0.93, 0.80), bar2_a * 0.96)

    return (col[0], col[1], col[2], tile_a)


def render_rgba(size):
    """Render size x size RGBA bytes with 3x3 supersampling."""
    offs = (-0.3333, 0.0, 0.3333)
    out = bytearray(size * size * 4)
    idx = 0
    for y in range(size):
        for x in range(size):
            sr = sg = sb = sa = 0.0
            for oy in offs:
                v = ((y + 0.5 + oy) / size) * 2.0 - 1.0
                for ox in offs:
                    u = ((x + 0.5 + ox) / size) * 2.0 - 1.0
                    r, g, b, a = sample_pixel(u, v, float(size))
                    sr += r * a
                    sg += g * a
                    sb += b * a
                    sa += a
            n = 9.0
            a_avg = sa / n
            if a_avg > 1e-5:
                r_avg = sr / sa
                g_avg = sg / sa
                b_avg = sb / sa
            else:
                r_avg = g_avg = b_avg = 0.0
            out[idx] = int(clamp(r_avg, 0.0, 1.0) * 255.0 + 0.5)
            out[idx + 1] = int(clamp(g_avg, 0.0, 1.0) * 255.0 + 0.5)
            out[idx + 2] = int(clamp(b_avg, 0.0, 1.0) * 255.0 + 0.5)
            out[idx + 3] = int(clamp(a_avg, 0.0, 1.0) * 255.0 + 0.5)
            idx += 4
    return bytes(out)


def encode_png(w, h, rgba):
    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    raw = bytearray()
    stride = w * 4
    for y in range(h):
        raw.append(0)
        raw.extend(rgba[y * stride : (y + 1) * stride])
    idat = zlib.compress(bytes(raw), 9)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def encode_dib_ico(w, h, rgba):
    """Encode standard 32-bit BGRA DIB + 1-bpp AND mask for <256px ICO entries.
    Windows Task Manager / Explorer ExtractIconEx requires DIB format for small sizes."""
    # BITMAPINFOHEADER: biHeight is 2*h (XOR color bitmap + AND mask)
    bih = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, w * h * 4, 0, 0, 0, 0)
    xor_bits = bytearray(w * h * 4)
    # Bottom-up BGRA rows
    dst = 0
    for y in range(h - 1, -1, -1):
        row_off = y * w * 4
        for x in range(w):
            p = row_off + x * 4
            xor_bits[dst] = rgba[p + 2]      # B
            xor_bits[dst + 1] = rgba[p + 1]  # G
            xor_bits[dst + 2] = rgba[p]      # R
            xor_bits[dst + 3] = rgba[p + 3]  # A
            dst += 4
    # 1-bpp AND mask (bottom-up, rows padded to 4-byte boundary; 1 = transparent, 0 = opaque)
    and_stride = ((w + 31) // 32) * 4
    and_bits = bytearray(and_stride * h)
    for y in range(h):
        src_y = h - 1 - y
        row_off = src_y * w * 4
        and_row = y * and_stride
        for x in range(w):
            if rgba[row_off + x * 4 + 3] < 16:
                and_bits[and_row + (x >> 3)] |= 0x80 >> (x & 7)
    return bih + bytes(xor_bits) + bytes(and_bits)


def encode_ico(sizes):
    images = []
    for s in sizes:
        rgba = render_rgba(s)
        payload = encode_png(s, s, rgba) if s >= 256 else encode_dib_ico(s, s, rgba)
        images.append((s, payload, rgba))

    header = struct.pack("<HHH", 0, 1, len(images))
    entries = bytearray()
    offset = 6 + 16 * len(images)
    for s, payload, _ in images:
        dim = 0 if s >= 256 else s
        entries.extend(struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(payload), offset))
        offset += len(payload)
    blob = bytearray(header)
    blob.extend(entries)
    for _, payload, _ in images:
        blob.extend(payload)
    return bytes(blob), images


def write_x11_header(path, size, rgba):
    vals = []
    for i in range(0, len(rgba), 4):
        r, g, b, a = rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]
        argb = (a << 24) | (r << 16) | (g << 8) | b
        vals.append(f"0x{argb:08x}u")
    lines = [
        "/* Auto-generated by scripts/gen_musicplayer_icon.py — do not edit by hand. */",
        "#ifndef MUSICPLAYER_ICON_X11_H",
        "#define MUSICPLAYER_ICON_X11_H",
        "",
        f"#define FASTC_APP_ICON_W {size}",
        f"#define FASTC_APP_ICON_H {size}",
        "",
        "static const u32 FASTC_APP_ICON_ARGB[] = {",
    ]
    for i in range(0, len(vals), 8):
        lines.append("    " + ", ".join(vals[i : i + 8]) + ",")
    lines.extend([
        "};",
        "",
        "#endif /* MUSICPLAYER_ICON_X11_H */",
        "",
    ])
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_dir = os.path.join(root, "apps", "musicplayer")
    ico_path = os.path.join(out_dir, "icon.ico")
    rc_path = os.path.join(out_dir, "icon.rc")
    x11_path = os.path.join(out_dir, "icon_x11.h")

    ico_bytes, images = encode_ico([16, 24, 32, 48, 256])
    with open(ico_path, "wb") as f:
        f.write(ico_bytes)
    rc_text = (
        '1 ICON "icon.ico"\n'
        '\n'
        '1 VERSIONINFO\n'
        'FILEVERSION 1,0,0,0\n'
        'PRODUCTVERSION 1,0,0,0\n'
        'FILEOS 0x40004L\n'
        'FILETYPE 0x1L\n'
        'BEGIN\n'
        '    BLOCK "StringFileInfo"\n'
        '    BEGIN\n'
        '        BLOCK "040904B0"\n'
        '        BEGIN\n'
        '            VALUE "FileDescription", "Music Player\\0"\n'
        '            VALUE "ProductName", "Music Player\\0"\n'
        '            VALUE "InternalName", "musicplayer\\0"\n'
        '            VALUE "OriginalFilename", "musicplayer.exe\\0"\n'
        '            VALUE "FileVersion", "1.0.0.0\\0"\n'
        '            VALUE "ProductVersion", "1.0.0.0\\0"\n'
        '        END\n'
        '    END\n'
        '    BLOCK "VarFileInfo"\n'
        '    BEGIN\n'
        '        VALUE "Translation", 0x0409, 1200\n'
        '    END\n'
        'END\n'
    )
    with open(rc_path, "w", encoding="utf-8") as f:
        f.write(rc_text)

    # Use 32x32 ARGB for compact Linux X11 _NET_WM_ICON (4 KiB in .rodata)
    rgba32 = [rgba for (s, _, rgba) in images if s == 32][0]
    write_x11_header(x11_path, 32, rgba32)
    print(f"Generated {ico_path} ({len(ico_bytes)} bytes), {rc_path}, {x11_path}")


if __name__ == "__main__":
    main()
