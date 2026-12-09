#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
#include <sys/stat.h>

#include "dependable_c.h"
#include "marshal.h"
#include "app_api.h"

static int32 read_small_file(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 0;
    }
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
        buf[--n] = '\0';
    }
    return n > 0;
}

static void read_or_na(const char *path, char *dst, size_t cap) {
    if (!read_small_file(path, dst, cap)) {
        snprintf(dst, cap, "N/A");
    }
}

static void fmt_bytes_buf(uint64 bytes, char *dst, size_t cap) {
    const double KIB = 1024.0;
    const double MIB = KIB * 1024.0;
    const double GIB = MIB * 1024.0;
    const double TIB = GIB * 1024.0;
    double b = (double)bytes;
    if (b >= TIB)      snprintf(dst, cap, "%.2f TiB", b / TIB);
    else if (b >= GIB) snprintf(dst, cap, "%.2f GiB", b / GIB);
    else if (b >= MIB) snprintf(dst, cap, "%.1f MiB", b / MIB);
    else if (b >= KIB) snprintf(dst, cap, "%.1f KiB", b / KIB);
    else               snprintf(dst, cap, "%llu B", (unsigned long long)bytes);
}

static void smbios_chassis_name(const char *id_str, char *dst, size_t cap) {
    int id = atoi(id_str);
    const char *name = "Chassis";
    switch (id) {
        case 1:  name = "Other"; break;
        case 2:  name = "Unknown"; break;
        case 3:  name = "Desktop"; break;
        case 4:  name = "Low Profile Desktop"; break;
        case 6:  name = "Mini Tower"; break;
        case 7:  name = "Tower"; break;
        case 8:  name = "Portable"; break;
        case 9:  name = "Laptop"; break;
        case 10: name = "Notebook"; break;
        case 13: name = "All in One"; break;
        case 17: name = "Main Server Chassis"; break;
        case 23: name = "Rack Mount Chassis"; break;
        case 30: name = "Tablet"; break;
        case 31: name = "Convertible"; break;
        case 35: name = "Mini PC"; break;
    }
    snprintf(dst, cap, "%s (%d)", name, id);
}

static void collect_os_static(OsInfo *os) {
    snprintf(os->distro_name, sizeof(os->distro_name), "Linux");
    FILE *f = fopen("/etc/os-release", "rb");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "PRETTY_NAME=", 12) == 0) {
                char *p = line + 12;
                if (*p == '"') p++;
                size_t len = strlen(p);
                while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r' || p[len - 1] == '"')) {
                    p[--len] = '\0';
                }
                if (len > 0) snprintf(os->distro_name, sizeof(os->distro_name), "%s", p);
                break;
            }
        }
        fclose(f);
    }
    read_or_na("/proc/sys/kernel/hostname", os->hostname, sizeof(os->hostname));
    read_or_na("/proc/sys/kernel/osrelease", os->kernel_release, sizeof(os->kernel_release));
    read_or_na("/proc/sys/kernel/version", os->kernel_version, sizeof(os->kernel_version));

    struct utsname u;
    if (uname(&u) == 0) {
        snprintf(os->architecture, sizeof(os->architecture), "%s", u.machine);
    } else {
        snprintf(os->architecture, sizeof(os->architecture), "unknown");
    }
}

static void append_csv(char *dst, size_t cap, const char *item) {
    size_t cur = strlen(dst);
    if (cur > 0 && cur + 2 < cap) {
        dst[cur++] = ',';
        dst[cur++] = ' ';
        dst[cur] = '\0';
    }
    if (cur + strlen(item) + 1 < cap) {
        strcat(dst, item);
    }
}

static void collect_cpu_static(CpuInfo *cpu) {
    snprintf(cpu->model_name, sizeof(cpu->model_name), "Unknown CPU");
    snprintf(cpu->vendor_id, sizeof(cpu->vendor_id), "Unknown");

    FILE *f = fopen("/proc/cpuinfo", "rb");
    if (f) {
        char line[2048];
        int32 got_model = 0, got_vendor = 0, got_flags = 0;
        while (fgets(line, sizeof(line), f)) {
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = '\0';
            char *key = line;
            char *val = colon + 1;
            while (*val == ' ' || *val == '\t') val++;
            size_t vlen = strlen(val);
            while (vlen > 0 && (val[vlen - 1] == '\n' || val[vlen - 1] == '\r')) val[--vlen] = '\0';

            if (strncmp(key, "processor", 9) == 0) {
                cpu->logical_cores++;
            } else if (!got_model && strncmp(key, "model name", 10) == 0) {
                snprintf(cpu->model_name, sizeof(cpu->model_name), "%s", val);
                got_model = 1;
            } else if (!got_vendor && strncmp(key, "vendor_id", 9) == 0) {
                snprintf(cpu->vendor_id, sizeof(cpu->vendor_id), "%s", val);
                got_vendor = 1;
            } else if (cpu->physical_cores == 0 && strncmp(key, "cpu cores", 9) == 0) {
                cpu->physical_cores = atoi(val);
            } else if (!got_flags && strncmp(key, "flags", 5) == 0) {
                snprintf(cpu->flags_raw, sizeof(cpu->flags_raw), "%s", val);
                got_flags = 1;
            }
        }
        fclose(f);
    }
    if (cpu->logical_cores < 1) cpu->logical_cores = 1;
    if (cpu->logical_cores > MAX_CORES) cpu->logical_cores = MAX_CORES;
    if (cpu->physical_cores < 1) cpu->physical_cores = cpu->logical_cores;

    struct utsname u;
    if (uname(&u) == 0) snprintf(cpu->architecture, sizeof(cpu->architecture), "%s", u.machine);

    char tmp[64];
    if (read_small_file("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", tmp, sizeof(tmp))) {
        cpu->max_mhz = atof(tmp) / 1000.0;
    }
    if (read_small_file("/sys/devices/system/cpu/cpu0/cpufreq/base_frequency", tmp, sizeof(tmp))) {
        cpu->base_mhz = atof(tmp) / 1000.0;
    }

    /* Cache hierarchy */
    for (int32 i = 0; i < MAX_CACHES; i++) {
        char path[128], lvl[16];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu0/cache/index%d/level", i);
        if (!read_small_file(path, lvl, sizeof(lvl))) break;
        CpuCache *c = &cpu->caches[cpu->cache_count++];
        c->level = atoi(lvl);
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu0/cache/index%d/type", i);
        read_or_na(path, c->type, sizeof(c->type));
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu0/cache/index%d/size", i);
        read_or_na(path, c->size, sizeof(c->size));
    }

    /* Tokenize CPU flags in-place inside flags_raw */
    char *p = cpu->flags_raw;
    while (*p && cpu->flag_count < MAX_FLAGS) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
        cpu->all_flags[cpu->flag_count++] = start;

        if (!strcmp(start, "mmx") || !strcmp(start, "sse") || !strcmp(start, "sse2") ||
            !strcmp(start, "pni") || !strcmp(start, "ssse3") || !strcmp(start, "sse4_1") ||
            !strcmp(start, "sse4_2") || !strcmp(start, "avx") || !strcmp(start, "avx2") ||
            !strcmp(start, "fma") || !strcmp(start, "avx512f")) {
            append_csv(cpu->simd_summary, sizeof(cpu->simd_summary), start);
        } else if (!strcmp(start, "aes") || !strcmp(start, "sha_ni") || !strcmp(start, "pclmulqdq") ||
                   !strcmp(start, "rdrand") || !strcmp(start, "rdseed") || !strcmp(start, "smep") || !strcmp(start, "smap")) {
            append_csv(cpu->crypto_summary, sizeof(cpu->crypto_summary), start);
        } else if (!strcmp(start, "vmx") || !strcmp(start, "svm") || !strcmp(start, "hypervisor")) {
            append_csv(cpu->virt_summary, sizeof(cpu->virt_summary), start);
        }
    }

    /* Cache hwmon CPU temp path once */
    for (int32 h = 0; h < 12; h++) {
        char path[128], name[64];
        snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/name", h);
        if (!read_small_file(path, name, sizeof(name))) continue;
        if (!strcmp(name, "coretemp") || !strcmp(name, "k10temp") || !strcmp(name, "zenpower") || !strcmp(name, "acpitz")) {
            snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/temp1_input", h);
            if (access(path, R_OK) == 0) {
                snprintf(cpu->temp_hwmon_path, sizeof(cpu->temp_hwmon_path), "%s", path);
                break;
            }
        }
    }
}

static void collect_motherboard_static(MotherboardInfo *mb) {
    read_or_na("/sys/devices/virtual/dmi/id/board_vendor", mb->vendor, sizeof(mb->vendor));
    read_or_na("/sys/devices/virtual/dmi/id/board_name", mb->name, sizeof(mb->name));
    read_or_na("/sys/devices/virtual/dmi/id/board_version", mb->version, sizeof(mb->version));
    read_or_na("/sys/devices/virtual/dmi/id/bios_vendor", mb->bios_vendor, sizeof(mb->bios_vendor));
    read_or_na("/sys/devices/virtual/dmi/id/bios_version", mb->bios_version, sizeof(mb->bios_version));
    read_or_na("/sys/devices/virtual/dmi/id/bios_date", mb->bios_date, sizeof(mb->bios_date));
    char raw_ch[32];
    if (read_small_file("/sys/devices/virtual/dmi/id/chassis_type", raw_ch, sizeof(raw_ch))) {
        smbios_chassis_name(raw_ch, mb->chassis_type, sizeof(mb->chassis_type));
    } else {
        snprintf(mb->chassis_type, sizeof(mb->chassis_type), "N/A");
    }
}

static int cmp_storage(const void *a, const void *b) {
    const StorageDevice *da = (const StorageDevice *)a;
    const StorageDevice *db = (const StorageDevice *)b;
    int oa = strcmp(da->kind, "Optical") == 0;
    int ob = strcmp(db->kind, "Optical") == 0;
    if (oa != ob) return oa - ob;
    return strcmp(da->name, db->name);
}

static void collect_storage_static(SystemInfo *info) {
    DIR *d = opendir("/sys/block");
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL && info->storage_count < MAX_STORAGE) {
            const char *name = ent->d_name;
            if (name[0] == '.' || !strncmp(name, "loop", 4) || !strncmp(name, "ram", 3) ||
                !strncmp(name, "zram", 4) || !strncmp(name, "dm-", 3)) continue;
            char path[256], sz_str[64];
            snprintf(path, sizeof(path), "/sys/block/%s/size", name);
            if (!read_small_file(path, sz_str, sizeof(sz_str))) continue;
            uint64 sectors = strtoull(sz_str, NULL, 10);
            if (sectors == 0) continue;

            StorageDevice *dev = &info->storage[info->storage_count++];
            snprintf(dev->name, sizeof(dev->name), "%s", name);
            dev->size_bytes = sectors * 512ULL;
            snprintf(path, sizeof(path), "/sys/block/%s/device/model", name);
            read_or_na(path, dev->model, sizeof(dev->model));

            if (!strncmp(name, "nvme", 4)) {
                snprintf(dev->kind, sizeof(dev->kind), "NVMe SSD");
            } else if (!strncmp(name, "sr", 2)) {
                snprintf(dev->kind, sizeof(dev->kind), "Optical");
            } else {
                char rot[16];
                snprintf(path, sizeof(path), "/sys/block/%s/queue/rotational", name);
                if (read_small_file(path, rot, sizeof(rot))) {
                    snprintf(dev->kind, sizeof(dev->kind), rot[0] == '0' ? "SSD" : "HDD");
                } else {
                    snprintf(dev->kind, sizeof(dev->kind), "Unknown");
                }
            }
        }
        closedir(d);
    }
    if (info->storage_count > 1) {
        qsort(info->storage, (size_t)info->storage_count, sizeof(StorageDevice), cmp_storage);
    }

    FILE *f = fopen("/proc/mounts", "rb");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f) && info->mount_count < MAX_MOUNTS) {
            char dev[128], mp[128], fs[32];
            if (sscanf(line, "%127s %127s %31s", dev, mp, fs) != 3) continue;
            if (strncmp(dev, "/dev/", 5) != 0 || strncmp(dev, "/dev/loop", 9) == 0) continue;
            struct statvfs st;
            if (statvfs(mp, &st) == 0 && st.f_blocks > 0) {
                uint64 fr = st.f_frsize > 0 ? (uint64)st.f_frsize : (uint64)st.f_bsize;
                uint64 total = (uint64)st.f_blocks * fr;
                uint64 free_b = (uint64)st.f_bavail * fr;
                MountInfo *m = &info->mounts[info->mount_count++];
                snprintf(m->device, sizeof(m->device), "%s", dev);
                snprintf(m->mount_point, sizeof(m->mount_point), "%s", mp);
                snprintf(m->fs_type, sizeof(m->fs_type), "%s", fs);
                m->total_bytes = total;
                m->free_bytes = free_b;
                m->used_bytes = total > free_b ? total - free_b : 0;
            }
        }
        fclose(f);
    }
}

static void collect_gpus_static(SystemInfo *info) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && info->gpu_count < MAX_GPUS) {
        const char *name = ent->d_name;
        if (strncmp(name, "card", 4) != 0 || strchr(name, '-') != NULL) continue;
        char path[256], vendor_hex[32];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/device/vendor", name);
        if (!read_small_file(path, vendor_hex, sizeof(vendor_hex))) continue;

        GpuInfo *g = &info->gpus[info->gpu_count++];
        snprintf(g->card_name, sizeof(g->card_name), "%s", name);
        if (!strcmp(vendor_hex, "0x10de"))      snprintf(g->vendor, sizeof(g->vendor), "NVIDIA");
        else if (!strcmp(vendor_hex, "0x1002")) snprintf(g->vendor, sizeof(g->vendor), "AMD");
        else if (!strcmp(vendor_hex, "0x8086")) snprintf(g->vendor, sizeof(g->vendor), "Intel");
        else if (!strcmp(vendor_hex, "0x1af4")) snprintf(g->vendor, sizeof(g->vendor), "VirtIO / QEMU");
        else if (!strcmp(vendor_hex, "0x15ad")) snprintf(g->vendor, sizeof(g->vendor), "VMware");
        else                                    snprintf(g->vendor, sizeof(g->vendor), "%s", vendor_hex);

        snprintf(path, sizeof(path), "/sys/class/drm/%s/device/device", name);
        read_or_na(path, g->device_id, sizeof(g->device_id));

        char link_buf[256];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/device/driver", name);
        ssize_t ln = readlink(path, link_buf, sizeof(link_buf) - 1);
        if (ln > 0) {
            link_buf[ln] = '\0';
            char *slash = strrchr(link_buf, '/');
            snprintf(g->driver, sizeof(g->driver), "%s", slash ? slash + 1 : link_buf);
        } else {
            snprintf(g->driver, sizeof(g->driver), "N/A");
        }

        char vram_str[64];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/device/mem_info_vram_total", name);
        if (read_small_file(path, vram_str, sizeof(vram_str))) {
            g->vram_bytes = strtoull(vram_str, NULL, 10);
            g->has_vram = g->vram_bytes > 0;
        }
    }
    closedir(d);
}

static int cmp_iface(const void *a, const void *b) {
    const NetInterface *ia = (const NetInterface *)a;
    const NetInterface *ib = (const NetInterface *)b;
    int la = strcmp(ia->name, "lo") == 0;
    int lb = strcmp(ib->name, "lo") == 0;
    if (la != lb) return la - lb;
    return strcmp(ia->name, ib->name);
}

static void collect_net_static(SystemInfo *info) {
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && info->iface_count < MAX_IFACES) {
        const char *name = ent->d_name;
        if (name[0] == '.') continue;
        NetInterface *ni = &info->interfaces[info->iface_count++];
        snprintf(ni->name, sizeof(ni->name), "%s", name);
        ni->speed_mbps = -1;

        char path[256], tmp[64];
        snprintf(path, sizeof(path), "/sys/class/net/%s/operstate", name);
        read_or_na(path, ni->operstate, sizeof(ni->operstate));
        snprintf(path, sizeof(path), "/sys/class/net/%s/address", name);
        read_or_na(path, ni->mac_address, sizeof(ni->mac_address));
        snprintf(path, sizeof(path), "/sys/class/net/%s/speed", name);
        if (read_small_file(path, tmp, sizeof(tmp))) {
            int sp = atoi(tmp);
            if (sp > 0) ni->speed_mbps = sp;
        }
        snprintf(path, sizeof(path), "/sys/class/net/%s/wireless", name);
        ni->is_wireless = (access(path, F_OK) == 0);

        char link_buf[256];
        snprintf(path, sizeof(path), "/sys/class/net/%s/device/driver", name);
        ssize_t ln = readlink(path, link_buf, sizeof(link_buf) - 1);
        if (ln > 0) {
            link_buf[ln] = '\0';
            char *slash = strrchr(link_buf, '/');
            snprintf(ni->driver, sizeof(ni->driver), "%s", slash ? slash + 1 : link_buf);
        } else {
            snprintf(ni->driver, sizeof(ni->driver), "N/A");
        }
    }
    closedir(d);
    if (info->iface_count > 1) {
        qsort(info->interfaces, (size_t)info->iface_count, sizeof(NetInterface), cmp_iface);
    }
}

static void poll_ram_live(RamInfo *ram) {
    FILE *f = fopen("/proc/meminfo", "rb");
    if (!f) return;
    uint64 mem_total = 0, mem_avail = 0, mem_free = 0, buffers = 0, cached = 0, swap_total = 0, swap_free = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char key[64];
        unsigned long long kb = 0;
        if (sscanf(line, "%63[^:]: %llu", key, &kb) == 2) {
            uint64 bytes = (uint64)kb * 1024ULL;
            if (!strcmp(key, "MemTotal"))          mem_total = bytes;
            else if (!strcmp(key, "MemAvailable")) mem_avail = bytes;
            else if (!strcmp(key, "MemFree"))      mem_free = bytes;
            else if (!strcmp(key, "Buffers"))      buffers = bytes;
            else if (!strcmp(key, "Cached"))       cached = bytes;
            else if (!strcmp(key, "SwapTotal"))    swap_total = bytes;
            else if (!strcmp(key, "SwapFree"))     swap_free = bytes;
        }
    }
    fclose(f);
    ram->total_bytes = mem_total;
    ram->available_bytes = mem_avail > 0 ? mem_avail : mem_free;
    ram->used_bytes = mem_total > ram->available_bytes ? mem_total - ram->available_bytes : 0;
    ram->buffers_bytes = buffers;
    ram->cached_bytes = cached;
    ram->swap_total = swap_total;
    ram->swap_used = swap_total > swap_free ? swap_total - swap_free : 0;
}

/* Populate an Unravel/Marshal serialized root handle with schema + tooltip comments. */
static void populate_marshal_snapshot(SystemInfo *info) {
    if (info->marshal_handle) {
        marshal_handle_free((MarshalHandleHeader *)info->marshal_handle);
        info->marshal_handle = NULL;
    }
    MarshalHandleHeader *h = marshal_handle_create_root(4096, "SystemInfo", MARSHAL_STRUCT_UNIT_METADATA, "Hardware inventory snapshot");
    if (!h) return;

    struct { char *name; char *val; char *comment; } text_fields[] = {
        { "cpu_model",    info->cpu.model_name,        "Processor model string from /proc/cpuinfo" },
        { "cpu_vendor",   info->cpu.vendor_id,         "CPU vendor ID" },
        { "cpu_arch",     info->cpu.architecture,      "Instruction set architecture" },
        { "board_vendor", info->motherboard.vendor,    "Motherboard manufacturer (DMI/SMBIOS)" },
        { "board_name",   info->motherboard.name,      "Motherboard product name (DMI/SMBIOS)" },
        { "bios_version", info->motherboard.bios_version, "BIOS/UEFI firmware version" },
        { "os_distro",    info->os.distro_name,        "Linux distribution PRETTY_NAME" },
        { "os_kernel",    info->os.kernel_release,     "Linux kernel release" },
        { "hostname",     info->os.hostname,           "System network hostname" },
    };

    for (size_t i = 0; i < sizeof(text_fields) / sizeof(text_fields[0]); i++) {
        MarshalStructMember m;
        memset(&m, 0, sizeof(m));
        m.type = MARSHAL_TYPE_TEXT;
        m.unit = MARSHAL_MEMBER_UNIT_CONTENT;
        m.vector = 1;
        m.name = text_fields[i].name;
        m.comment = text_fields[i].comment;
        marshal_member_access_write_text(h, text_fields[i].name, MARSHAL_ALLOCATION_ROOT_ID, 0, text_fields[i].val, &m);
    }

    info->marshal_handle = h;
    info->marshal_bytes = marshal_handle_write_buffer_size(h);
}

static void build_summary_line(SystemInfo *info) {
    char ram_str[32], stor_str[32];
    fmt_bytes_buf(info->ram.total_bytes, ram_str, sizeof(ram_str));

    uint64 total_stor = 0;
    const char *stor_kind = "";
    for (int32 i = 0; i < info->storage_count; i++) {
        if (strcmp(info->storage[i].kind, "Optical") == 0) continue;
        total_stor += info->storage[i].size_bytes;
        if (!stor_kind[0]) stor_kind = info->storage[i].kind;
    }
    fmt_bytes_buf(total_stor, stor_str, sizeof(stor_str));

    char gpu_part[96] = "";
    if (info->gpu_count > 0) {
        if (info->gpus[0].has_vram) {
            char vb[32];
            fmt_bytes_buf(info->gpus[0].vram_bytes, vb, sizeof(vb));
            snprintf(gpu_part, sizeof(gpu_part), "  |  %s GPU (%s)", info->gpus[0].vendor, vb);
        } else {
            snprintf(gpu_part, sizeof(gpu_part), "  |  %s GPU", info->gpus[0].vendor);
        }
    }

    char stor_part[96] = "";
    if (total_stor > 0) {
        snprintf(stor_part, sizeof(stor_part), "  |  %s %s", stor_str, stor_kind);
    }

    snprintf(
        info->summary_line,
        sizeof(info->summary_line),
        "%s (%dC/%dT)  |  %s RAM%s%s  |  %s",
        info->cpu.model_name,
        info->cpu.physical_cores,
        info->cpu.logical_cores,
        ram_str,
        gpu_part,
        stor_part,
        info->os.distro_name
    );
}

static void latch_cpu_peaks(CpuInfo *cpu) {
    cpu->display_peak_total = cpu->window_peak_total;
    cpu->window_peak_total = cpu->total_usage_pct;
    for (int32 i = 0; i < cpu->logical_cores; i++) {
        cpu->per_core_display_peak[i] = cpu->per_core_window_peak[i];
        cpu->per_core_window_peak[i] = cpu->per_core_usage[i];
    }
}

void sysinfo_poll_cpu_fast(SystemInfo *info) {
    CpuInfo *cpu = &info->cpu;
    FILE *f = fopen("/proc/stat", "rb");
    if (!f) return;

    int32 head = cpu->history_head;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cpu", 3) != 0) break;
        char label[16];
        unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, irq = 0, sirq = 0, st = 0;
        int parsed = sscanf(line, "%15s %llu %llu %llu %llu %llu %llu %llu %llu",
                            label, &u, &n, &s, &id, &io, &irq, &sirq, &st);
        if (parsed < 5) continue;
        CpuTick tick;
        tick.idle = (uint64)(id + io);
        tick.total = (uint64)(u + n + s + id + io + irq + sirq + st);

        if (strcmp(label, "cpu") == 0) {
            if (cpu->has_prev_ticks) {
                uint64 dt = tick.total - cpu->prev_total_tick.total;
                uint64 di = tick.idle - cpu->prev_total_tick.idle;
                double pct = (dt > 0 && dt > di) ? (double)(dt - di) * 100.0 / (double)dt : 0.0;
                if (pct > 100.0) pct = 100.0;
                cpu->total_usage_pct = pct;
                cpu->total_history[head] = (float)pct;
                if (pct > cpu->window_peak_total) cpu->window_peak_total = pct;
            }
            cpu->prev_total_tick = tick;
        } else {
            int idx = atoi(label + 3);
            if (idx >= 0 && idx < cpu->logical_cores) {
                if (cpu->has_prev_ticks) {
                    uint64 dt = tick.total - cpu->prev_core_ticks[idx].total;
                    uint64 di = tick.idle - cpu->prev_core_ticks[idx].idle;
                    double pct = (dt > 0 && dt > di) ? (double)(dt - di) * 100.0 / (double)dt : 0.0;
                    if (pct > 100.0) pct = 100.0;
                    cpu->per_core_usage[idx] = pct;
                    cpu->per_core_history[idx][head] = (float)pct;
                    if (pct > cpu->per_core_window_peak[idx]) cpu->per_core_window_peak[idx] = pct;
                }
                cpu->prev_core_ticks[idx] = tick;
            }
        }
    }
    fclose(f);

    if (cpu->has_prev_ticks) {
        cpu->history_head = (head + 1) % CPU_HISTORY_LEN;
        if (!cpu->has_latched_peak) {
            latch_cpu_peaks(cpu);
            cpu->has_latched_peak = 1;
        }
    }
    cpu->has_prev_ticks = 1;
}

void sysinfo_poll_live(SystemInfo *info, double dt_seconds) {
    CpuInfo *cpu = &info->cpu;
    latch_cpu_peaks(cpu);

    /* Per-core frequencies */
    double sum = 0.0;
    int32 valid = 0;
    for (int32 i = 0; i < cpu->logical_cores; i++) {
        char path[128], tmp[32];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i);
        if (read_small_file(path, tmp, sizeof(tmp))) {
            double mhz = atof(tmp) / 1000.0;
            cpu->per_core_mhz[i] = mhz;
            sum += mhz;
            valid++;
        }
    }
    if (valid > 0) cpu->avg_mhz = sum / (double)valid;

    /* Cached hwmon temp */
    cpu->has_temp = 0;
    if (cpu->temp_hwmon_path[0]) {
        char tmp[32];
        if (read_small_file(cpu->temp_hwmon_path, tmp, sizeof(tmp))) {
            cpu->temp_celsius = atof(tmp) / 1000.0;
            cpu->has_temp = 1;
        }
    }

    poll_ram_live(&info->ram);

    /* Network RX/TX rates */
    for (int32 i = 0; i < info->iface_count; i++) {
        NetInterface *ni = &info->interfaces[i];
        char p1[160], p2[160], s1[32], s2[32];
        snprintf(p1, sizeof(p1), "/sys/class/net/%s/statistics/rx_bytes", ni->name);
        snprintf(p2, sizeof(p2), "/sys/class/net/%s/statistics/tx_bytes", ni->name);
        if (!read_small_file(p1, s1, sizeof(s1)) || !read_small_file(p2, s2, sizeof(s2))) continue;
        uint64 rx = strtoull(s1, NULL, 10);
        uint64 tx = strtoull(s2, NULL, 10);
        if (ni->has_prev_stats && dt_seconds > 0.0) {
            ni->rx_bytes_per_s = rx >= ni->rx_bytes ? (double)(rx - ni->rx_bytes) / dt_seconds : 0.0;
            ni->tx_bytes_per_s = tx >= ni->tx_bytes ? (double)(tx - ni->tx_bytes) / dt_seconds : 0.0;
        }
        ni->rx_bytes = rx;
        ni->tx_bytes = tx;
        ni->has_prev_stats = 1;
    }

    char up[64];
    if (read_small_file("/proc/uptime", up, sizeof(up))) {
        info->os.uptime_seconds = atof(up);
    }
}

void sysinfo_collect_static(SystemInfo *info) {
    void *old_h = info->marshal_handle;
    memset(info, 0, sizeof(*info));
    info->marshal_handle = old_h;

    collect_os_static(&info->os);
    collect_cpu_static(&info->cpu);
    collect_motherboard_static(&info->motherboard);
    collect_storage_static(info);
    collect_gpus_static(info);
    collect_net_static(info);
    poll_ram_live(&info->ram);
    build_summary_line(info);
    populate_marshal_snapshot(info);
    sysinfo_poll_live(info, 0.0);
    sysinfo_poll_cpu_fast(info);
}

void sysinfo_free(SystemInfo *info) {
    if (info->marshal_handle) {
        marshal_handle_free((MarshalHandleHeader *)info->marshal_handle);
        info->marshal_handle = NULL;
    }
}
