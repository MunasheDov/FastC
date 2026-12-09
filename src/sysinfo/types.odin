package hwinfo

import "core:fmt"

Cpu_Cache :: struct {
	level: int,
	type:  string, // "Data", "Instruction", "Unified"
	size:  string, // e.g. "32K", "256K", "16384K"
}

CPU_HISTORY_LEN :: 150

Cpu_Tick :: struct {
	user:   u64,
	sys:    u64,
	iowait: u64,
	idle:   u64,
	total:  u64,
}

Cpu_Info :: struct {
	// Static
	model_name:     string,
	vendor_id:      string,
	architecture:   string,
	physical_cores: int,
	logical_cores:  int,
	base_mhz:       f64,
	max_mhz:        f64,
	caches:         []Cpu_Cache,
	flags:          string,
	all_flags:      []string,
	simd_summary:   string,
	crypto_summary: string,
	virt_summary:   string,
	temp_hwmon_path: string,

	// Live raw samples (pre-sized to logical_cores during static collection)
	total_usage_pct:  f64,
	total_user_pct:   f64,
	total_sys_pct:    f64,
	total_iowait_pct: f64,
	avg_mhz:          f64,
	temp_celsius:     f64,
	has_temp:         bool,
	per_core_mhz:     []f64,
	per_core_usage:   []f64,
	per_core_user:    []f64,
	per_core_sys:     []f64,
	per_core_iowait:  []f64,

	// History ring buffers (60 samples @ 4 Hz = 15s)
	history_head:     int,
	total_history:    [CPU_HISTORY_LEN]f32,
	per_core_history: [][CPU_HISTORY_LEN]f32,

	// Windowed peak readout (latched once per 1s slice for calm, honest numeric readouts)
	has_latched_peak:      bool,
	window_peak_total:     f64,
	display_peak_total:    f64,
	per_core_window_peak:  []f64,
	per_core_display_peak: []f64,

	// Frame-rate-independent smoothed + peak-hold display values
	smooth_total:           f64,
	peak_total:             f64,
	smooth_user:            f64,
	smooth_sys:             f64,
	smooth_iowait:          f64,
	per_core_smooth:        []f64,
	per_core_peak:          []f64,
	per_core_smooth_user:   []f64,
	per_core_smooth_sys:    []f64,
	per_core_smooth_iowait: []f64,

	// Previous tick state for delta calculation
	prev_total_tick: Cpu_Tick,
	prev_core_ticks: []Cpu_Tick,
	has_prev_ticks:  bool,
}

Ram_Info :: struct {
	total_bytes:     u64,
	used_bytes:      u64,
	available_bytes: u64,
	cached_bytes:    u64,
	buffers_bytes:   u64,
	swap_total:      u64,
	swap_used:       u64,
}

Motherboard_Info :: struct {
	vendor:       string,
	name:         string,
	version:      string,
	bios_vendor:  string,
	bios_version: string,
	bios_date:    string,
	chassis_type: string,
}

Mount_Info :: struct {
	device:      string,
	mount_point: string,
	fs_type:     string,
	total_bytes: u64,
	used_bytes:  u64,
	free_bytes:  u64,
}

Storage_Device :: struct {
	name:       string, // e.g. "nvme0n1", "sda"
	model:      string,
	size_bytes: u64,
	kind:       string, // "NVMe", "SSD", "HDD", "Unknown"
}

Gpu_Info :: struct {
	card_name:  string, // e.g. "card0"
	vendor:     string,
	device_id:  string,
	driver:     string,
	vram_bytes: u64,
	has_vram:   bool,
}

Net_Interface :: struct {
	name:           string,
	operstate:      string, // "up", "down", "unknown"
	mac_address:    string,
	speed_mbps:     int,    // -1 if unknown / virtual
	is_wireless:    bool,
	driver:         string,

	// Live counters & computed rates
	rx_bytes:       u64,
	tx_bytes:       u64,
	rx_bytes_per_s: f64,
	tx_bytes_per_s: f64,
	has_prev_stats: bool,
}

Os_Info :: struct {
	distro_name:    string,
	kernel_release: string,
	kernel_version: string,
	architecture:   string,
	hostname:       string,
	uptime_seconds: f64,
}

// ZII-valid root container.
// Static strings & slices are allocated from the caller's grouped-lifetime arena.
// Live metrics update in-place without heap allocations.
System_Info :: struct {
	summary_line: string,
	cpu:          Cpu_Info,
	ram:          Ram_Info,
	motherboard:  Motherboard_Info,
	storage:      []Storage_Device,
	mounts:       []Mount_Info,
	gpus:         []Gpu_Info,
	interfaces:   []Net_Interface,
	os:           Os_Info,
}

// Formatting helpers (allocate into context.temp_allocator by default)

format_bytes :: proc(bytes: u64, allocator := context.temp_allocator) -> string {
	KIB :: 1024.0
	MIB :: KIB * 1024.0
	GIB :: MIB * 1024.0
	TIB :: GIB * 1024.0

	b := f64(bytes)
	switch {
	case b >= TIB:
		return fmt.aprintf("%.2f TiB", b / TIB, allocator = allocator)
	case b >= GIB:
		return fmt.aprintf("%.2f GiB", b / GIB, allocator = allocator)
	case b >= MIB:
		return fmt.aprintf("%.1f MiB", b / MIB, allocator = allocator)
	case b >= KIB:
		return fmt.aprintf("%.1f KiB", b / KIB, allocator = allocator)
	case:
		return fmt.aprintf("%d B", bytes, allocator = allocator)
	}
}

format_rate :: proc(bytes_per_sec: f64, allocator := context.temp_allocator) -> string {
	KIB :: 1024.0
	MIB :: KIB * 1024.0
	GIB :: MIB * 1024.0

	switch {
	case bytes_per_sec >= GIB:
		return fmt.aprintf("%.2f GiB/s", bytes_per_sec / GIB, allocator = allocator)
	case bytes_per_sec >= MIB:
		return fmt.aprintf("%.2f MiB/s", bytes_per_sec / MIB, allocator = allocator)
	case bytes_per_sec >= KIB:
		return fmt.aprintf("%.1f KiB/s", bytes_per_sec / KIB, allocator = allocator)
	case:
		return fmt.aprintf("%.0f B/s", bytes_per_sec, allocator = allocator)
	}
}

format_freq_mhz :: proc(mhz: f64, allocator := context.temp_allocator) -> string {
	if mhz <= 0 {
		return "N/A"
	}
	if mhz >= 1000.0 {
		return fmt.aprintf("%.2f GHz", mhz / 1000.0, allocator = allocator)
	}
	return fmt.aprintf("%.0f MHz", mhz, allocator = allocator)
}

format_link_speed :: proc(mbps: int, allocator := context.temp_allocator) -> string {
	if mbps <= 0 {
		return "N/A"
	}
	if mbps >= 1000 {
		gbps := f64(mbps) / 1000.0
		if mbps % 1000 == 0 {
			return fmt.aprintf("%d Gbps", mbps / 1000, allocator = allocator)
		}
		return fmt.aprintf("%.1f Gbps", gbps, allocator = allocator)
	}
	return fmt.aprintf("%d Mbps", mbps, allocator = allocator)
}

format_uptime :: proc(seconds: f64, allocator := context.temp_allocator) -> string {
	total := u64(max(seconds, 0))
	days := total / 86400
	hours := (total % 86400) / 3600
	mins := (total % 3600) / 60
	secs := total % 60
	if days > 0 {
		return fmt.aprintf("%dd %02dh %02dm %02ds", days, hours, mins, secs, allocator = allocator)
	}
	return fmt.aprintf("%02dh %02dm %02ds", hours, mins, secs, allocator = allocator)
}
