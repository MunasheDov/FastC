package hwinfo

import "core:math"

// Collects all static hardware and OS inventory into `info`, allocating strings
// and slices from `allocator` (intended to be a grouped-lifetime arena).
// Also performs an initial live metrics sample so all fields are immediately populated.
collect_static_info :: proc(info: ^System_Info, allocator := context.allocator) {
	_collect_static(info, allocator)
	_poll_live(info, 0)
}

// Updates live dynamic metrics (RAM usage, temperatures, network throughput, uptime) in-place.
poll_live_metrics :: proc(info: ^System_Info, dt_seconds: f64) {
	_poll_live(info, dt_seconds)
}

// Fast-path poll for CPU utilization and per-core clocks (~0.1ms, safe at 4 Hz).
poll_cpu_fast :: proc(info: ^System_Info) {
	_poll_cpu_fast(&info.cpu)
}

// Per-frame asymmetric EMA smoothing + peak-hold gravity decay for calm, responsive CPU visuals.
update_cpu_smoothing :: proc(info: ^System_Info, dt_seconds: f64) {
	if dt_seconds <= 0 {
		return
	}
	cpu := &info.cpu

	TAU_UP   :: 0.16
	TAU_DOWN :: 0.55
	PEAK_DECAY_PER_SEC :: 22.0 // percentage points per second

	step_ema :: proc(cur, target, dt: f64) -> f64 {
		tau := target >= cur ? TAU_UP : TAU_DOWN
		alpha := 1.0 - math.exp(-dt / tau)
		return cur + alpha * (target - cur)
	}

	step_peak :: proc(peak, raw, smoothed, dt: f64) -> f64 {
		if raw >= peak {
			return raw
		}
		return max(peak - PEAK_DECAY_PER_SEC * dt, smoothed)
	}

	cpu.smooth_total = step_ema(cpu.smooth_total, cpu.total_usage_pct, dt_seconds)
	cpu.peak_total = step_peak(cpu.peak_total, cpu.total_usage_pct, cpu.smooth_total, dt_seconds)
	cpu.smooth_user = step_ema(cpu.smooth_user, cpu.total_user_pct, dt_seconds)
	cpu.smooth_sys = step_ema(cpu.smooth_sys, cpu.total_sys_pct, dt_seconds)
	cpu.smooth_iowait = step_ema(cpu.smooth_iowait, cpu.total_iowait_pct, dt_seconds)

	n := len(cpu.per_core_usage)
	for i in 0 ..< n {
		raw := cpu.per_core_usage[i]
		cpu.per_core_smooth[i] = step_ema(cpu.per_core_smooth[i], raw, dt_seconds)
		cpu.per_core_peak[i] = step_peak(cpu.per_core_peak[i], raw, cpu.per_core_smooth[i], dt_seconds)
		cpu.per_core_smooth_user[i] = step_ema(cpu.per_core_smooth_user[i], cpu.per_core_user[i], dt_seconds)
		cpu.per_core_smooth_sys[i] = step_ema(cpu.per_core_smooth_sys[i], cpu.per_core_sys[i], dt_seconds)
		cpu.per_core_smooth_iowait[i] = step_ema(cpu.per_core_smooth_iowait[i], cpu.per_core_iowait[i], dt_seconds)
	}
}
