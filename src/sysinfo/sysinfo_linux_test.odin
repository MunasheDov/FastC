package hwinfo

import "core:mem/virtual"
import "core:testing"

@(test)
test_parse_cpuinfo :: proc(t: ^testing.T) {
	sample := `processor	: 0
vendor_id	: AuthenticAMD
model name	: AMD Ryzen 9 7950X 16-Core Processor
cpu cores	: 16
flags		: fpu vme de pse tsc msr pae mce avx2 avx512f

processor	: 1
vendor_id	: AuthenticAMD
model name	: AMD Ryzen 9 7950X 16-Core Processor
cpu cores	: 16
flags		: fpu vme de pse tsc msr pae mce avx2 avx512f
`
	arena: virtual.Arena
	assert(virtual.arena_init_growing(&arena) == nil)
	defer virtual.arena_destroy(&arena)
	alloc := virtual.arena_allocator(&arena)

	cpu: Cpu_Info
	parse_cpuinfo(sample, &cpu, alloc)

	testing.expect_value(t, cpu.logical_cores, 2)
	testing.expect_value(t, cpu.physical_cores, 16)
	testing.expect_value(t, cpu.model_name, "AMD Ryzen 9 7950X 16-Core Processor")
	testing.expect_value(t, cpu.vendor_id, "AuthenticAMD")
}

@(test)
test_parse_meminfo :: proc(t: ^testing.T) {
	sample := `MemTotal:       32768000 kB
MemFree:         8000000 kB
MemAvailable:   20000000 kB
Buffers:          500000 kB
Cached:         10000000 kB
SwapTotal:       8000000 kB
SwapFree:        6000000 kB
`
	ram: Ram_Info
	parse_meminfo(sample, &ram)

	testing.expect_value(t, ram.total_bytes, u64(32768000) * 1024)
	testing.expect_value(t, ram.available_bytes, u64(20000000) * 1024)
	testing.expect_value(t, ram.used_bytes, u64(12768000) * 1024)
	testing.expect_value(t, ram.swap_total, u64(8000000) * 1024)
	testing.expect_value(t, ram.swap_used, u64(2000000) * 1024)
}

@(test)
test_cpu_usage_delta :: proc(t: ^testing.T) {
	t1, ok1 := parse_cpu_stat_line("cpu  100 0 100 800 0 0 0 0")
	t2, ok2 := parse_cpu_stat_line("cpu  150 0 150 900 0 0 0 0")
	testing.expect(t, ok1 && ok2)
	// delta total = 200, delta idle = 100 -> 50%
	pct := compute_usage_pct(t1, t2)
	testing.expect_value(t, pct, 50.0)
}

@(test)
test_formatters :: proc(t: ^testing.T) {
	testing.expect_value(t, format_bytes(1024 * 1024 * 1024), "1.00 GiB")
	testing.expect_value(t, format_freq_mhz(3600), "3.60 GHz")
	testing.expect_value(t, format_link_speed(2500), "2.5 Gbps")
	testing.expect_value(t, format_link_speed(1000), "1 Gbps")
	testing.expect_value(t, format_link_speed(-1), "N/A")
	testing.expect_value(t, format_uptime(90061), "1d 01h 01m 01s")
}

@(test)
test_live_collection_smoke :: proc(t: ^testing.T) {
	arena: virtual.Arena
	assert(virtual.arena_init_growing(&arena) == nil)
	defer virtual.arena_destroy(&arena)
	alloc := virtual.arena_allocator(&arena)

	info: System_Info
	collect_static_info(&info, alloc)
	poll_live_metrics(&info, 1.0)

	testing.expect(t, info.cpu.logical_cores >= 1)
	testing.expect(t, info.ram.total_bytes > 0)
	testing.expect(t, len(info.os.hostname) > 0)
}
