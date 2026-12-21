#include "binary_info.h"
#include "preview_api.h"

/* Bounds-checked binary summaries: ELF, PE and generic hex/strings. */

static u16 rd16le(const u8 *p) {
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static u32 rd32le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u64 rd64le(const u8 *p) {
    return (u64)rd32le(p) | ((u64)rd32le(p + 4) << 32);
}

static u16 rd16be(const u8 *p) {
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static u32 rd32be(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static u64 rd64be(const u8 *p) {
    return ((u64)rd32be(p) << 32) | (u64)rd32be(p + 4);
}

static u16 rd16e(const u8 *p, i32 be) {
    return be ? rd16be(p) : rd16le(p);
}

static u32 rd32e(const u8 *p, i32 be) {
    return be ? rd32be(p) : rd32le(p);
}

static u64 rd64e(const u8 *p, i32 be) {
    return be ? rd64be(p) : rd64le(p);
}

static const char *elf_machine(u16 m) {
    switch (m) {
        case 3: return "x86";
        case 40: return "ARM";
        case 62: return "x86-64";
        case 183: return "AArch64";
        case 243: return "RISC-V";
        default: return "unknown";
    }
}

static const char *elf_type(u16 t) {
    switch (t) {
        case 1: return "relocatable";
        case 2: return "executable";
        case 3: return "shared object";
        case 4: return "core";
        default: return "other";
    }
}

static void elf_section_name(const u8 *data, u32 len, i32 be, u64 shstr_off,
                             u32 shstr_size, u32 name_off, char *out, u32 cap) {
    out[0] = '\0';
    if (!cap || shstr_off >= len || shstr_size > len - shstr_off) return;
    u32 limit = shstr_size < 128 ? shstr_size : 128;
    const char *base = (const char *)(data + shstr_off);
    for (u32 i = 0; i < limit; ++i) {
        if (name_off + i >= shstr_size || base[name_off + i] == '\0') break;
        if (i + 1 >= cap) break;
        out[i] = base[name_off + i];
        out[i + 1] = '\0';
    }
    (void)be;
}

static void add_hex(char *out, u32 cap, const u8 *data, u32 len) {
    if (!out || cap < 8) return;
    StrBuf sb = sb_from_buf(out, cap);
    static const char *hexd = "0123456789abcdef";
    u32 limit = len < TM_PREVIEW_HEX_MAX ? len : TM_PREVIEW_HEX_MAX;
    for (u32 off = 0; off < limit && sb.len + 80 < sb.cap; off += 16) {
        sb_fmt(&sb, "%08x  ", off);
        for (u32 i = 0; i < 16; ++i) {
            if (off + i < limit) sb_fmt(&sb, "%c%c ", hexd[(data[off + i] >> 4) & 15], hexd[data[off + i] & 15]);
            else sb_cstr(&sb, "   ");
            if (i == 7) sb_char(&sb, ' ');
        }
        sb_cstr(&sb, " |");
        for (u32 i = 0; i < 16 && off + i < limit; ++i) {
            u8 c = data[off + i];
            sb_char(&sb, (c >= 32 && c < 127) ? (char)c : '.');
        }
        sb_cstr(&sb, "|\n");
    }
}

static void add_strings(char *out, u32 cap, const u8 *data, u32 len) {
    if (!out || cap < 16) return;
    StrBuf sb = sb_from_buf(out, cap);
    u32 count = 0;
    u32 limit = len < TM_PREVIEW_HEX_MAX * 4 ? len : TM_PREVIEW_HEX_MAX * 4;
    for (u32 i = 0; i < limit && count < 400 && sb.len + 8 < sb.cap; ) {
        u32 start = i;
        while (i < limit && data[i] >= 32 && data[i] < 127) i++;
        u32 run = i - start;
        if (run >= 4) {
            if (run > 120) run = 120;
            sb_s8(&sb, s8_from_parts(data + start, (isize)run));
            sb_char(&sb, '\n');
            count++;
        }
        if (i < limit) i++;
    }
}

static u32 analyze_elf(const u8 *data, u32 len, char *detail, u32 detail_cap) {
    if (len < 52) return TM_BINFMT_OTHER;
    i32 is64 = data[4] == 2;
    i32 be = data[5] == 2;
    if (data[4] != 1 && data[4] != 2) return TM_BINFMT_OTHER;
    u64 shoff;
    u16 phnum, shentsize, shnum, shstrndx;
    u16 machine;
    u16 type;
    u64 entry;
    if (is64) {
        if (len < 64) return TM_BINFMT_OTHER;
        type = rd16e(data + 16, be);
        machine = rd16e(data + 18, be);
        entry = rd64e(data + 24, be);
        shoff = rd64e(data + 40, be);
        phnum = rd16e(data + 56, be);
        shentsize = rd16e(data + 58, be);
        shnum = rd16e(data + 60, be);
        shstrndx = rd16e(data + 62, be);
    } else {
        type = rd16e(data + 16, be);
        machine = rd16e(data + 18, be);
        entry = (u64)rd32e(data + 24, be);
        shoff = (u64)rd32e(data + 32, be);
        phnum = rd16e(data + 44, be);
        shentsize = rd16e(data + 46, be);
        shnum = rd16e(data + 48, be);
        shstrndx = rd16e(data + 50, be);
    }
    StrBuf sb = sb_from_buf(detail, detail_cap);
    sb_fmt(&sb, "ELF %d-bit %s %s, %s\nentry 0x%llx, %u program headers, %u sections\n",
           is64 ? 64 : 32, be ? "MSB" : "LSB", elf_type(type), elf_machine(machine),
           (u64)entry, (unsigned)phnum, (unsigned)shnum);
    if (shnum > 0 && shnum < 512 && shentsize >= (is64 ? 64 : 40) &&
        shoff < len && (u64)shnum * (u64)shentsize <= len - shoff) {
        u64 str_off = 0;
        u32 str_size = 0;
        if (shstrndx < shnum) {
            const u8 *sh = data + shoff + (u64)shstrndx * shentsize;
            str_off = is64 ? rd64e(sh + 24, be) : (u64)rd32e(sh + 16, be);
            str_size = is64 ? rd32e(sh + 32, be) : rd32e(sh + 20, be);
        }
        sb_cstr(&sb, "Sections:\n");
        for (u32 i = 0; i < shnum && sb.len + 96 < sb.cap; ++i) {
            const u8 *sh = data + shoff + (u64)i * shentsize;
            u32 name_off = rd32e(sh, be);
            u32 sh_type = rd32e(sh + 4, be);
            u64 size = is64 ? rd64e(sh + 32, be) : (u64)rd32e(sh + 20, be);
            if (sh_type == 8) continue;
            char name[64];
            elf_section_name(data, len, be, str_off, str_size, name_off, name, sizeof(name));
            if (!name[0]) cstr_fmt(name, sizeof(name), "#%u", i);
            sb_fmt(&sb, "  %-18s 0x%llx\n", name, (u64)size);
        }
    }
    return TM_BINFMT_ELF;
}

static u32 analyze_pe(const u8 *data, u32 len, char *detail, u32 detail_cap) {
    if (len < 64) return TM_BINFMT_OTHER;
    u32 pe_off = rd32le(data + 0x3c);
    if (pe_off > len || len - pe_off < 24) return TM_BINFMT_OTHER;
    if (data[pe_off] != 'P' || data[pe_off + 1] != 'E' || data[pe_off + 2] != 0 || data[pe_off + 3] != 0)
        return TM_BINFMT_OTHER;
    u16 machine = rd16le(data + pe_off + 4);
    u16 sections = rd16le(data + pe_off + 6);
    u16 opt_size = rd16le(data + pe_off + 20);
    u32 opt_off = pe_off + 24;
    u16 magic = (opt_off + 2 <= len) ? rd16le(data + opt_off) : 0;
    i32 is64 = magic == 0x20b;
    u32 entry = 0;
    u16 subsystem = 0;
    if (opt_off + (is64 ? 112u : 96u) <= len && (magic == 0x10b || magic == 0x20b)) {
        entry = rd32le(data + opt_off + 16);
        subsystem = rd16le(data + opt_off + 68);
    }
    const char *arch = "unknown";
    switch (machine) {
        case 0x14c: arch = "x86"; break;
        case 0x8664: arch = "x86-64"; break;
        case 0x1c0: arch = "ARM"; break;
        case 0xaa64: arch = "AArch64"; break;
        default: break;
    }
    const char *sub = "unknown";
    switch (subsystem) {
        case 2: sub = "Windows GUI"; break;
        case 3: sub = "Windows console"; break;
        case 1: sub = "native"; break;
        case 9: sub = "Windows CE"; break;
        default: break;
    }
    StrBuf sb = sb_from_buf(detail, detail_cap);
    sb_fmt(&sb, "PE %s, %s subsystem\nentry RVA 0x%x, %u sections\n",
           arch, sub, entry, (unsigned)sections);
    u32 sec_off = opt_off + opt_size;
    if (sections > 0 && sections < 256 && (u64)sections * 40u <= len - sec_off) {
        sb_cstr(&sb, "Sections:\n");
        for (u32 i = 0; i < sections && sb.len + 96 < sb.cap; ++i) {
            const u8 *sh = data + sec_off + i * 40u;
            char name[9];
            for (i32 j = 0; j < 8; ++j) {
                u8 c = sh[j];
                name[j] = (c >= 32 && c < 127) ? (char)c : '\0';
                if (name[j] == '\0') break;
                name[j + 1] = '\0';
            }
            name[8] = '\0';
            u32 vsize = rd32le(sh + 8);
            u32 rsize = rd32le(sh + 16);
            sb_fmt(&sb, "  %-9s vsize 0x%x raw 0x%x\n", name, vsize, rsize);
        }
    }
    return TM_BINFMT_PE;
}

u32 binary_info_analyze(const u8 *data, u32 len, char *detail, u32 detail_cap,
                        char *hex, u32 hex_cap, char *strings, u32 strings_cap) {
    if (detail && detail_cap) detail[0] = '\0';
    if (hex && hex_cap) hex[0] = '\0';
    if (strings && strings_cap) strings[0] = '\0';
    if (!data || len == 0) return TM_BINFMT_NONE;
    u32 format = TM_BINFMT_OTHER;
    if (len >= 4 && data[0] == 0x7f && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') {
        format = analyze_elf(data, len, detail, detail_cap);
    } else if (len >= 2 && data[0] == 'M' && data[1] == 'Z') {
        format = analyze_pe(data, len, detail, detail_cap);
    } else if (len >= 2 && data[0] == '#' && data[1] == '!') {
        format = TM_BINFMT_SCRIPT;
        if (detail && detail_cap) {
            StrBuf sb = sb_from_buf(detail, detail_cap);
            sb_cstr(&sb, "Script: ");
            u32 n = 0;
            while (2 + n < len && n < 120 && data[2 + n] != '\n' && data[2 + n] != '\r') {
                u8 c = data[2 + n];
                sb_char(&sb, (c >= 32 && c < 127) ? (char)c : ' ');
                n++;
            }
            sb_char(&sb, '\n');
        }
    }
    if (detail && detail_cap && !detail[0]) {
        StrBuf sb = sb_from_buf(detail, detail_cap);
        sb_fmt(&sb, "Binary data, %u bytes sampled\n", (unsigned)len);
    }
    add_hex(hex, hex_cap, data, len);
    add_strings(strings, strings_cap, data, len);
    return format;
}
