package hwinfo

import "core:fmt"
import "core:os"
import "core:path/filepath"
import "core:slice"
import "core:strconv"
import "core:strings"
import os_sysinfo "core:sys/info"
import "core:sys/posix"

// Helper: read a small sysfs/procfs file into temp_allocator, trimmed.
@(private)
read_text_temp :: proc(path: string) -> (string, bool) {
	data, err := os.read_entire_file_from_path(path, context.temp_allocator)
	if err != nil {
		return "", false
	}
	return strings.trim_space(string(data)), true
}

@(private)
read_text_cloned :: proc(path: string, allocator := context.allocator) -> string {
	s, ok := read_text_temp(path)
	if !ok || len(s) == 0 {
		return "N/A"
	}
	return strings.clone(s, allocator)
}

@(private)
_collect_static :: proc(info: ^System_Info, allocator := context.allocator) {
	collect_os_static(&info.os, allocator)
	collect_cpu_static(&info.cpu, allocator)
	collect_motherboard_static(&info.motherboard, allocator)
	collect_storage_static(&info.storage, &info.mounts, allocator)
	collect_gpus_static(&info.gpus, allocator)
	collect_net_static(&info.interfaces, allocator)
	poll_ram_live(&info.ram)
	info.summary_line = build_summary_line(info, allocator)
}

@(private)
build_summary_line :: proc(info: ^System_Info, allocator := context.allocator) -> string {
	parts := make([dynamic]string, 0, 6, context.temp_allocator)
	append(&parts, fmt.tprintf("%s (%dC/%dT)", info.cpu.model_name, info.cpu.physical_cores, info.cpu.logical_cores))
	if info.ram.total_bytes > 0 {
		append(&parts, fmt.tprintf("%s RAM", format_bytes(info.ram.total_bytes)))
	}
	if len(info.gpus) > 0 {
		g := info.gpus[0]
		if g.has_vram {
			append(&parts, fmt.tprintf("%s GPU (%s)", g.vendor, format_bytes(g.vram_bytes)))
		} else {
			append(&parts, fmt.tprintf("%s GPU", g.vendor))
		}
	}
	if len(info.storage) > 0 {
		total_storage: u64 = 0
		primary_kind := ""
		for d in info.storage {
			if d.kind == "Optical" {
				continue
			}
			total_storage += d.size_bytes
			if len(primary_kind) == 0 {
				primary_kind = d.kind
			}
		}
		if total_storage > 0 {
			append(&parts, fmt.tprintf("%s %s", format_bytes(total_storage), primary_kind))
		}
	}
	append(&parts, info.os.distro_name)
	return strings.join(parts[:], "  |  ", allocator)
}

@(private)
_poll_live :: proc(info: ^System_Info, dt_seconds: f64) {
	latch_cpu_window_peaks(&info.cpu)
	poll_cpu_freqs(&info.cpu)
	poll_cpu_temp(&info.cpu)
	poll_ram_live(&info.ram)
	poll_net_live(info.interfaces, dt_seconds)
	poll_uptime_live(&info.os)
}

@(private)
_poll_cpu_fast :: proc(cpu: ^Cpu_Info) {
	poll_cpu_live(cpu)
}

// ---------------------------------------------------------------------------
// OS / Kernel
// ---------------------------------------------------------------------------

@(private)
collect_os_static :: proc(os_info: ^Os_Info, allocator := context.allocator) {
	// /etc/os-release
	os_info.distro_name = "Linux"
	if text, ok := read_text_temp("/etc/os-release"); ok {
		for line in strings.split_lines_iterator(&text) {
			if strings.has_prefix(line, "PRETTY_NAME=") {
				val := strings.trim_prefix(line, "PRETTY_NAME=")
				val = strings.trim(val, "\"")
				if len(val) > 0 {
					os_info.distro_name = strings.clone(val, allocator)
				}
				break
			}
		}
	}

	os_info.hostname = read_text_cloned("/proc/sys/kernel/hostname", allocator)
	os_info.kernel_release = read_text_cloned("/proc/sys/kernel/osrelease", allocator)
	os_info.kernel_version = read_text_cloned("/proc/sys/kernel/version", allocator)

	// Architecture via uname
	u: posix.utsname
	if posix.uname(&u) == 0 {
		arch := strings.clone_from_cstring(cstring(&u.machine[0]), allocator)
		os_info.architecture = arch
	} else {
		os_info.architecture = "unknown"
	}
}

@(private)
poll_uptime_live :: proc(os_info: ^Os_Info) {
	if text, ok := read_text_temp("/proc/uptime"); ok {
		fields := strings.fields(text, context.temp_allocator)
		if len(fields) >= 1 {
			if val, parse_ok := strconv.parse_f64(fields[0]); parse_ok {
				os_info.uptime_seconds = val
			}
		}
	}
}

// ---------------------------------------------------------------------------
// CPU
// ---------------------------------------------------------------------------

@(private)
parse_cpuinfo :: proc(text: string, cpu: ^Cpu_Info, allocator := context.allocator) {
	logical := 0
	physical_cores := 0
	model := ""
	vendor := ""
	flags := ""

	rest := text
	for line in strings.split_lines_iterator(&rest) {
		colon := strings.index_byte(line, ':')
		if colon < 0 {
			continue
		}
		key := strings.trim_space(line[:colon])
		val := strings.trim_space(line[colon + 1:])

		switch key {
		case "processor":
			logical += 1
		case "model name":
			if len(model) == 0 {
				model = val
			}
		case "vendor_id":
			if len(vendor) == 0 {
				vendor = val
			}
		case "cpu cores":
			if physical_cores == 0 {
				if n, ok := strconv.parse_int(val); ok {
					physical_cores = n
				}
			}
		case "flags":
			if len(flags) == 0 {
				flags = val
			}
		}
	}

	cpu.logical_cores = max(logical, 1)
	cpu.physical_cores = physical_cores > 0 ? physical_cores : cpu.logical_cores
	cpu.model_name = len(model) > 0 ? strings.clone(model, allocator) : "Unknown CPU"
	cpu.vendor_id = len(vendor) > 0 ? strings.clone(vendor, allocator) : "Unknown"
	cpu.flags = len(flags) > 0 ? strings.clone(flags, allocator) : "N/A"
}

@(private)
collect_cpu_static :: proc(cpu: ^Cpu_Info, allocator := context.allocator) {
	if text, ok := read_text_temp("/proc/cpuinfo"); ok {
		parse_cpuinfo(text, cpu, allocator)
	} else {
		cpu.model_name = strings.clone(os_sysinfo.cpu_name(), allocator)
		cpu.vendor_id = "Unknown"
		if phys, log, cok := os_sysinfo.cpu_core_count(); cok {
			cpu.physical_cores = phys
			cpu.logical_cores = log
		} else {
			cpu.logical_cores = 1
			cpu.physical_cores = 1
		}
	}

	// Pre-parse and categorize CPU flags once into the grouped-lifetime arena
	if len(cpu.flags) > 0 && cpu.flags != "N/A" {
		raw_flags := strings.fields(cpu.flags, allocator)
		cpu.all_flags = raw_flags
		simd := make([dynamic]string, 0, 16, context.temp_allocator)
		crypto := make([dynamic]string, 0, 16, context.temp_allocator)
		virt := make([dynamic]string, 0, 8, context.temp_allocator)
		for fl in raw_flags {
			switch fl {
			case "mmx", "sse", "sse2", "pni", "ssse3", "sse4_1", "sse4_2", "avx", "avx2", "fma", "f16c", "avx512f", "avx512dq", "avx512bw", "avx512vl":
				append(&simd, fl)
			case "aes", "sha_ni", "pclmulqdq", "rdrand", "rdseed", "smep", "smap":
				append(&crypto, fl)
			case "vmx", "svm", "hypervisor":
				append(&virt, fl)
			}
		}
		if len(simd) > 0 { cpu.simd_summary = strings.join(simd[:], ", ", allocator) }
		if len(crypto) > 0 { cpu.crypto_summary = strings.join(crypto[:], ", ", allocator) }
		if len(virt) > 0 { cpu.virt_summary = strings.join(virt[:], ", ", allocator) }
	}

	// Discover CPU hwmon temp path once instead of probing 12 paths every second
	for h in 0 ..< 12 {
		name_path := fmt.tprintf("/sys/class/hwmon/hwmon%d/name", h)
		name, ok := read_text_temp(name_path)
		if !ok {
			continue
		}
		if name == "coretemp" || name == "k10temp" || name == "zenpower" || name == "acpitz" {
			tp := fmt.tprintf("/sys/class/hwmon/hwmon%d/temp1_input", h)
			if os.exists(tp) {
				cpu.temp_hwmon_path = strings.clone(tp, allocator)
				break
			}
		}
	}

	// Architecture
	u: posix.utsname
	if posix.uname(&u) == 0 {
		cpu.architecture = strings.clone_from_cstring(cstring(&u.machine[0]), allocator)
	} else {
		cpu.architecture = "unknown"
	}

	// Base / Max frequency from cpufreq (kHz -> MHz)
	if s, ok := read_text_temp("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq"); ok {
		if khz, pok := strconv.parse_f64(s); pok {
			cpu.max_mhz = khz / 1000.0
		}
	}
	if s, ok := read_text_temp("/sys/devices/system/cpu/cpu0/cpufreq/base_frequency"); ok {
		if khz, pok := strconv.parse_f64(s); pok {
			cpu.base_mhz = khz / 1000.0
		}
	}

	// Cache hierarchy from /sys/devices/system/cpu/cpu0/cache/index*
	caches := make([dynamic]Cpu_Cache, 0, 8, context.temp_allocator)
	for idx in 0 ..< 8 {
		base := fmt.tprintf("/sys/devices/system/cpu/cpu0/cache/index%d", idx)
		lvl_str, ok_lvl := read_text_temp(fmt.tprintf("%s/level", base))
		if !ok_lvl {
			break
		}
		lvl, _ := strconv.parse_int(lvl_str)
		ctype := read_text_cloned(fmt.tprintf("%s/type", base), allocator)
		csize := read_text_cloned(fmt.tprintf("%s/size", base), allocator)
		append(&caches, Cpu_Cache{level = lvl, type = ctype, size = csize})
	}
	if len(caches) > 0 {
		cpu.caches = slice.clone(caches[:], allocator)
	}

	// Pre-size live arrays from grouped-lifetime arena (multi-element thinking)
	n := cpu.logical_cores
	cpu.per_core_mhz = make([]f64, n, allocator)
	cpu.per_core_usage = make([]f64, n, allocator)
	cpu.per_core_user = make([]f64, n, allocator)
	cpu.per_core_sys = make([]f64, n, allocator)
	cpu.per_core_iowait = make([]f64, n, allocator)
	cpu.per_core_history = make([][CPU_HISTORY_LEN]f32, n, allocator)
	cpu.per_core_window_peak = make([]f64, n, allocator)
	cpu.per_core_display_peak = make([]f64, n, allocator)
	cpu.per_core_smooth = make([]f64, n, allocator)
	cpu.per_core_peak = make([]f64, n, allocator)
	cpu.per_core_smooth_user = make([]f64, n, allocator)
	cpu.per_core_smooth_sys = make([]f64, n, allocator)
	cpu.per_core_smooth_iowait = make([]f64, n, allocator)
	cpu.prev_core_ticks = make([]Cpu_Tick, n, allocator)
}

@(private)
parse_cpu_stat_line :: proc(line: string) -> (Cpu_Tick, bool) {
	fields := strings.fields(line, context.temp_allocator)
	if len(fields) < 5 {
		return {}, false
	}
	user, _ := strconv.parse_u64(fields[1])
	nice, _ := strconv.parse_u64(fields[2])
	sys, _ := strconv.parse_u64(fields[3])
	idle, _ := strconv.parse_u64(fields[4])
	iowait: u64 = 0
	irq: u64 = 0
	softirq: u64 = 0
	steal: u64 = 0
	if len(fields) > 5 { iowait, _ = strconv.parse_u64(fields[5]) }
	if len(fields) > 6 { irq, _ = strconv.parse_u64(fields[6]) }
	if len(fields) > 7 { softirq, _ = strconv.parse_u64(fields[7]) }
	if len(fields) > 8 { steal, _ = strconv.parse_u64(fields[8]) }

	idle_all := idle + iowait
	total := user + nice + sys + idle_all + irq + softirq + steal
	return Cpu_Tick{
		user   = user + nice,
		sys    = sys + irq + softirq + steal,
		iowait = iowait,
		idle   = idle_all,
		total  = total,
	}, true
}

@(private)
compute_usage_breakdown :: proc(prev, curr: Cpu_Tick) -> (total_pct, user_pct, sys_pct, iowait_pct: f64) {
	dt := curr.total - prev.total
	if dt == 0 {
		return 0, 0, 0, 0
	}
	fdt := f64(dt)
	di := curr.idle - prev.idle
	busy := dt > di ? dt - di : 0
	total_pct = clamp(f64(busy) * 100.0 / fdt, 0.0, 100.0)
	user_pct = clamp(f64(curr.user - prev.user) * 100.0 / fdt, 0.0, 100.0)
	sys_pct = clamp(f64(curr.sys - prev.sys) * 100.0 / fdt, 0.0, 100.0)
	iowait_pct = clamp(f64(curr.iowait - prev.iowait) * 100.0 / fdt, 0.0, 100.0)
	return
}

@(private)
compute_usage_pct :: proc(prev, curr: Cpu_Tick) -> f64 {
	t, _, _, _ := compute_usage_breakdown(prev, curr)
	return t
}

@(private)
poll_cpu_live :: proc(cpu: ^Cpu_Info) {
	// 1. /proc/stat for total & per-core utilization + breakdown
	if text, ok := read_text_temp("/proc/stat"); ok {
		head := cpu.history_head
		rest := text
		for line in strings.split_lines_iterator(&rest) {
			if strings.has_prefix(line, "cpu ") {
				if tick, tok := parse_cpu_stat_line(line); tok {
					if cpu.has_prev_ticks {
						t, u, s, io := compute_usage_breakdown(cpu.prev_total_tick, tick)
						cpu.total_usage_pct = t
						cpu.total_user_pct = u
						cpu.total_sys_pct = s
						cpu.total_iowait_pct = io
						cpu.total_history[head] = f32(t)
						cpu.window_peak_total = max(cpu.window_peak_total, t)
					}
					cpu.prev_total_tick = tick
				}
			} else if strings.has_prefix(line, "cpu") {
				space := strings.index_byte(line, ' ')
				if space > 3 {
					if idx, iok := strconv.parse_int(line[3:space]); iok && idx >= 0 && idx < len(cpu.per_core_usage) {
						if tick, tok := parse_cpu_stat_line(line); tok {
							if cpu.has_prev_ticks {
								t, u, s, io := compute_usage_breakdown(cpu.prev_core_ticks[idx], tick)
								cpu.per_core_usage[idx] = t
								cpu.per_core_user[idx] = u
								cpu.per_core_sys[idx] = s
								cpu.per_core_iowait[idx] = io
								cpu.per_core_history[idx][head] = f32(t)
								cpu.per_core_window_peak[idx] = max(cpu.per_core_window_peak[idx], t)
							}
							cpu.prev_core_ticks[idx] = tick
						}
					}
				}
			} else {
				// All cpu/cpuN lines are at the top of /proc/stat; skip intr/ctxt/softirq
				break
			}
		}
		if cpu.has_prev_ticks {
			cpu.history_head = (head + 1) % CPU_HISTORY_LEN
			if !cpu.has_latched_peak {
				latch_cpu_window_peaks(cpu)
				cpu.has_latched_peak = true
			}
		}
		cpu.has_prev_ticks = true
	}
}

@(private)
poll_cpu_freqs :: proc(cpu: ^Cpu_Info) {
	// Per-core current frequency (kHz -> MHz), polled at 1 Hz
	sum_mhz: f64 = 0
	valid_cores := 0
	for i in 0 ..< len(cpu.per_core_mhz) {
		path := fmt.tprintf("/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i)
		if s, ok := read_text_temp(path); ok {
			if khz, pok := strconv.parse_f64(s); pok {
				mhz := khz / 1000.0
				cpu.per_core_mhz[i] = mhz
				sum_mhz += mhz
				valid_cores += 1
			}
		}
	}
	if valid_cores > 0 {
		cpu.avg_mhz = sum_mhz / f64(valid_cores)
	}
}

@(private)
latch_cpu_window_peaks :: proc(cpu: ^Cpu_Info) {
	cpu.display_peak_total = cpu.window_peak_total
	cpu.window_peak_total = cpu.total_usage_pct
	for i in 0 ..< len(cpu.per_core_display_peak) {
		cpu.per_core_display_peak[i] = cpu.per_core_window_peak[i]
		cpu.per_core_window_peak[i] = cpu.per_core_usage[i]
	}
}

@(private)
poll_cpu_temp :: proc(cpu: ^Cpu_Info) {
	if len(cpu.temp_hwmon_path) == 0 {
		cpu.has_temp = false
		return
	}
	if tstr, tok := read_text_temp(cpu.temp_hwmon_path); tok {
		if milli, pok := strconv.parse_f64(tstr); pok {
			cpu.temp_celsius = milli / 1000.0
			cpu.has_temp = true
			return
		}
	}
	cpu.has_temp = false
}

// ---------------------------------------------------------------------------
// RAM
// ---------------------------------------------------------------------------

@(private)
parse_meminfo :: proc(text: string, ram: ^Ram_Info) {
	mem_total: u64
	mem_avail: u64
	mem_free: u64
	buffers: u64
	cached: u64
	swap_total: u64
	swap_free: u64

	rest := text
	for line in strings.split_lines_iterator(&rest) {
		colon := strings.index_byte(line, ':')
		if colon < 0 {
			continue
		}
		key := strings.trim_space(line[:colon])
		fields := strings.fields(line[colon + 1:], context.temp_allocator)
		if len(fields) == 0 {
			continue
		}
		kb, ok := strconv.parse_u64(fields[0])
		if !ok {
			continue
		}
		bytes := kb * 1024

		switch key {
		case "MemTotal":
			mem_total = bytes
		case "MemAvailable":
			mem_avail = bytes
		case "MemFree":
			mem_free = bytes
		case "Buffers":
			buffers = bytes
		case "Cached":
			cached = bytes
		case "SwapTotal":
			swap_total = bytes
		case "SwapFree":
			swap_free = bytes
		}
	}

	ram.total_bytes = mem_total
	ram.available_bytes = mem_avail > 0 ? mem_avail : mem_free
	ram.used_bytes = mem_total > ram.available_bytes ? mem_total - ram.available_bytes : 0
	ram.buffers_bytes = buffers
	ram.cached_bytes = cached
	ram.swap_total = swap_total
	ram.swap_used = swap_total > swap_free ? swap_total - swap_free : 0
}

@(private)
poll_ram_live :: proc(ram: ^Ram_Info) {
	if text, ok := read_text_temp("/proc/meminfo"); ok {
		parse_meminfo(text, ram)
	}
}

// ---------------------------------------------------------------------------
// Motherboard / BIOS (DMI)
// ---------------------------------------------------------------------------

@(private)
smbios_chassis_name :: proc(id_str: string, allocator := context.allocator) -> string {
	id, ok := strconv.parse_int(id_str)
	if !ok {
		return strings.clone(id_str, allocator)
	}
	name: string
	switch id {
	case 1:  name = "Other"
	case 2:  name = "Unknown"
	case 3:  name = "Desktop"
	case 4:  name = "Low Profile Desktop"
	case 5:  name = "Pizza Box"
	case 6:  name = "Mini Tower"
	case 7:  name = "Tower"
	case 8:  name = "Portable"
	case 9:  name = "Laptop"
	case 10: name = "Notebook"
	case 11: name = "Hand Held"
	case 13: name = "All in One"
	case 14: name = "Sub Notebook"
	case 17: name = "Main Server Chassis"
	case 23: name = "Rack Mount Chassis"
	case 30: name = "Tablet"
	case 31: name = "Convertible"
	case 32: name = "Detachable"
	case 35: name = "Mini PC"
	case:    name = "Chassis"
	}
	return fmt.aprintf("%s (%d)", name, id, allocator = allocator)
}

@(private)
collect_motherboard_static :: proc(mb: ^Motherboard_Info, allocator := context.allocator) {
	DMI :: "/sys/devices/virtual/dmi/id"
	mb.vendor = read_text_cloned(DMI + "/board_vendor", allocator)
	mb.name = read_text_cloned(DMI + "/board_name", allocator)
	mb.version = read_text_cloned(DMI + "/board_version", allocator)
	mb.bios_vendor = read_text_cloned(DMI + "/bios_vendor", allocator)
	mb.bios_version = read_text_cloned(DMI + "/bios_version", allocator)
	mb.bios_date = read_text_cloned(DMI + "/bios_date", allocator)
	if raw_ch, ok := read_text_temp(DMI + "/chassis_type"); ok && len(raw_ch) > 0 {
		mb.chassis_type = smbios_chassis_name(raw_ch, allocator)
	} else {
		mb.chassis_type = "N/A"
	}
}

// ---------------------------------------------------------------------------
// Storage & Mounts
// ---------------------------------------------------------------------------

@(private)
collect_storage_static :: proc(
	devices_out: ^[]Storage_Device,
	mounts_out: ^[]Mount_Info,
	allocator := context.allocator,
) {
	// 1. Block devices from /sys/block
	devs := make([dynamic]Storage_Device, 0, 8, context.temp_allocator)
	if entries, err := os.read_all_directory_by_path("/sys/block", context.temp_allocator); err == nil {
		for entry in entries {
			name := entry.name
			// Skip virtual/loop/ram/dm devices
			if strings.has_prefix(name, "loop") ||
			   strings.has_prefix(name, "ram") ||
			   strings.has_prefix(name, "zram") ||
			   strings.has_prefix(name, "dm-") {
				continue
			}

			size_sectors: u64 = 0
			if s, ok := read_text_temp(fmt.tprintf("/sys/block/%s/size", name)); ok {
				size_sectors, _ = strconv.parse_u64(s)
			}
			if size_sectors == 0 {
				continue
			}

			model := read_text_cloned(fmt.tprintf("/sys/block/%s/device/model", name), allocator)
			kind := "Unknown"
			if strings.has_prefix(name, "nvme") {
				kind = "NVMe SSD"
			} else if strings.has_prefix(name, "sr") {
				kind = "Optical"
			} else if rot, ok := read_text_temp(fmt.tprintf("/sys/block/%s/queue/rotational", name)); ok {
				kind = rot == "0" ? "SSD" : "HDD"
			}

			append(&devs, Storage_Device{
				name       = strings.clone(name, allocator),
				model      = model,
				size_bytes = size_sectors * 512,
				kind       = kind,
			})
		}
	}
	if len(devs) > 0 {
		// Sort fixed drives (NVMe/SSD/HDD) ahead of Optical drives
		slice.sort_by(devs[:], proc(a, b: Storage_Device) -> bool {
			if a.kind == "Optical" && b.kind != "Optical" { return false }
			if b.kind == "Optical" && a.kind != "Optical" { return true }
			return a.name < b.name
		})
		devices_out^ = slice.clone(devs[:], allocator)
	}

	// 2. Real mounted filesystems from /proc/mounts + statvfs
	mounts := make([dynamic]Mount_Info, 0, 8, context.temp_allocator)
	if text, ok := read_text_temp("/proc/mounts"); ok {
		rest := text
		for line in strings.split_lines_iterator(&rest) {
			fields := strings.fields(line, context.temp_allocator)
			if len(fields) < 3 {
				continue
			}
			dev := fields[0]
			mp := fields[1]
			fs := fields[2]

			if !strings.has_prefix(dev, "/dev/") {
				continue
			}
			// Skip snap/loop mounts
			if strings.has_prefix(dev, "/dev/loop") {
				continue
			}

			mp_cstr := strings.clone_to_cstring(mp, context.temp_allocator)
			st: posix.statvfs_t
			if posix.statvfs(mp_cstr, &st) == .OK && st.f_blocks > 0 {
				frsize := u64(st.f_frsize > 0 ? st.f_frsize : st.f_bsize)
				total := u64(st.f_blocks) * frsize
				free := u64(st.f_bavail) * frsize
				used := total > free ? total - free : 0
				append(&mounts, Mount_Info{
					device      = strings.clone(dev, allocator),
					mount_point = strings.clone(mp, allocator),
					fs_type     = strings.clone(fs, allocator),
					total_bytes = total,
					used_bytes  = used,
					free_bytes  = free,
				})
			}
		}
	}
	if len(mounts) > 0 {
		mounts_out^ = slice.clone(mounts[:], allocator)
	}
}

// ---------------------------------------------------------------------------
// GPUs (DRM)
// ---------------------------------------------------------------------------

@(private)
pci_vendor_name :: proc(vendor_hex: string) -> string {
	switch vendor_hex {
	case "0x10de": return "NVIDIA"
	case "0x1002": return "AMD"
	case "0x8086": return "Intel"
	case "0x1af4": return "VirtIO / QEMU"
	case "0x15ad": return "VMware"
	case:          return vendor_hex
	}
}

@(private)
collect_gpus_static :: proc(gpus_out: ^[]Gpu_Info, allocator := context.allocator) {
	gpus := make([dynamic]Gpu_Info, 0, 4, context.temp_allocator)
	if entries, err := os.read_all_directory_by_path("/sys/class/drm", context.temp_allocator); err == nil {
		for entry in entries {
			name := entry.name
			// Match card0, card1, etc. (exclude card0-DP-1 connectors)
			if !strings.has_prefix(name, "card") || strings.index_byte(name, '-') >= 0 {
				continue
			}
			dev_dir := fmt.tprintf("/sys/class/drm/%s/device", name)
			vendor_hex, ok_v := read_text_temp(fmt.tprintf("%s/vendor", dev_dir))
			if !ok_v {
				continue
			}
			dev_hex := read_text_cloned(fmt.tprintf("%s/device", dev_dir), allocator)

			driver := "N/A"
			if link, lerr := os.read_link(fmt.tprintf("%s/driver", dev_dir), context.temp_allocator); lerr == nil {
				driver = strings.clone(filepath.base(link), allocator)
			}

			vram: u64 = 0
			has_vram := false
			if vstr, vok := read_text_temp(fmt.tprintf("%s/mem_info_vram_total", dev_dir)); vok {
				if v, pok := strconv.parse_u64(vstr); pok && v > 0 {
					vram = v
					has_vram = true
				}
			}

			append(&gpus, Gpu_Info{
				card_name  = strings.clone(name, allocator),
				vendor     = strings.clone(pci_vendor_name(vendor_hex), allocator),
				device_id  = dev_hex,
				driver     = driver,
				vram_bytes = vram,
				has_vram   = has_vram,
			})
		}
	}
	if len(gpus) > 0 {
		gpus_out^ = slice.clone(gpus[:], allocator)
	}
}

// ---------------------------------------------------------------------------
// Network Interfaces
// ---------------------------------------------------------------------------

@(private)
collect_net_static :: proc(ifaces_out: ^[]Net_Interface, allocator := context.allocator) {
	ifaces := make([dynamic]Net_Interface, 0, 8, context.temp_allocator)
	if entries, err := os.read_all_directory_by_path("/sys/class/net", context.temp_allocator); err == nil {
		for entry in entries {
			name := entry.name
			base := fmt.tprintf("/sys/class/net/%s", name)

			operstate := read_text_cloned(fmt.tprintf("%s/operstate", base), allocator)
			mac := read_text_cloned(fmt.tprintf("%s/address", base), allocator)

			speed := -1
			if s, ok := read_text_temp(fmt.tprintf("%s/speed", base)); ok {
				if v, pok := strconv.parse_int(s); pok && v > 0 {
					speed = v
				}
			}

			is_wireless := os.exists(fmt.tprintf("%s/wireless", base))

			driver := "N/A"
			if link, lerr := os.read_link(fmt.tprintf("%s/device/driver", base), context.temp_allocator); lerr == nil {
				driver = strings.clone(filepath.base(link), allocator)
			}

			append(&ifaces, Net_Interface{
				name        = strings.clone(name, allocator),
				operstate   = operstate,
				mac_address = mac,
				speed_mbps  = speed,
				is_wireless = is_wireless,
				driver      = driver,
			})
		}
	}
	if len(ifaces) > 0 {
		// Sort real interfaces ahead of loopback ("lo")
		slice.sort_by(ifaces[:], proc(a, b: Net_Interface) -> bool {
			if a.name == "lo" { return false }
			if b.name == "lo" { return true }
			return a.name < b.name
		})
		ifaces_out^ = slice.clone(ifaces[:], allocator)
	}
}

@(private)
poll_net_live :: proc(ifaces: []Net_Interface, dt_seconds: f64) {
	for &iface in ifaces {
		rx_str, ok_rx := read_text_temp(fmt.tprintf("/sys/class/net/%s/statistics/rx_bytes", iface.name))
		tx_str, ok_tx := read_text_temp(fmt.tprintf("/sys/class/net/%s/statistics/tx_bytes", iface.name))
		if !ok_rx || !ok_tx {
			continue
		}
		rx, _ := strconv.parse_u64(rx_str)
		tx, _ := strconv.parse_u64(tx_str)

		if iface.has_prev_stats && dt_seconds > 0 {
			drx := rx >= iface.rx_bytes ? rx - iface.rx_bytes : 0
			dtx := tx >= iface.tx_bytes ? tx - iface.tx_bytes : 0
			iface.rx_bytes_per_s = f64(drx) / dt_seconds
			iface.tx_bytes_per_s = f64(dtx) / dt_seconds
		}
		iface.rx_bytes = rx
		iface.tx_bytes = tx
		iface.has_prev_stats = true
	}
}
