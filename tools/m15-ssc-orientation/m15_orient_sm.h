/*
 * m15_orient_sm.h - Shared 4-way physical orientation & rotation-lock state machine
 *
 * Used identically by both live 25 Hz BMA4xy streaming and offline CSV replay.
 * Outputs explicit physical top-edge names: top, bottom, left, right (initial: unknown).
 * Verified against real M15-T2 BMA4xy SSC output (no double Android orient):
 *   top=+Y, bottom=-Y, left=-X, right=+X, flat=+Z/-Z.
 */
#ifndef M15_ORIENT_SM_H
#define M15_ORIENT_SM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum m15_orient {
	M15_ORIENT_UNKNOWN = 0,
	M15_ORIENT_TOP = 1,    /* +Y: earpiece top edge up */
	M15_ORIENT_BOTTOM = 2, /* -Y: USB-C bottom edge up */
	M15_ORIENT_LEFT = 3,   /* -X: left long edge up */
	M15_ORIENT_RIGHT = 4,  /* +X: right long edge up */
};

struct m15_orient_cfg {
	double stable_ms;      /* Required continuous stability window (default 700 ms) */
	uint32_t min_samples;  /* Minimum consecutive samples in window (default 3) */
	double max_gap_ms;     /* Gap above which stale candidate is cleared (default 250 ms) */
	double min_g_mps2;     /* Lower static gravity norm bound (default 7.5 m/s^2) */
	double max_g_mps2;     /* Upper static gravity norm bound (default 12.5 m/s^2) */
	double flat_enter_deg; /* Tilt from vertical to enter flat state (default 65 deg) */
	double flat_exit_deg;  /* Tilt from vertical to exit flat state (default 55 deg) */
	double card_enter_deg; /* Max XY angle from cardinal to propose new candidate (default 30 deg) */
	double card_hold_deg;  /* Max XY angle from current cardinal to hold without reject (default 40 deg) */
	uint8_t min_status;    /* Minimum sample accuracy status (default 1; rejects 0=UNRELIABLE) */
	bool start_locked;
};

struct m15_orient_change_event {
	uint32_t seq;
	enum m15_orient from;
	enum m15_orient to;
	uint64_t dsp_ts_ticks;
	double dsp_rel_ms;
	int64_t host_mono_ns;
	double latency_ms;
	uint32_t cand_samples;
	float ax, ay, az;
};

struct m15_orient_lock_event {
	bool locked;
	enum m15_orient current;
	uint64_t dsp_ts_ticks;
	double dsp_rel_ms;
	int64_t host_mono_ns;
	const char *reason;
};

typedef void (*m15_orient_change_cb)(const struct m15_orient_change_event *ev, void *ctx);
typedef void (*m15_orient_lock_cb)(const struct m15_orient_lock_event *ev, void *ctx);

struct m15_orient_stats {
	size_t total_samples;
	size_t accepted_samples;
	size_t reject_nonfinite;
	size_t reject_unreliable;
	size_t reject_ts_nonmono;
	size_t reject_locked;
	size_t reject_dyn_accel;
	size_t reject_flat;
	size_t reject_diagonal;
	size_t gap_resets;
	size_t lock_transitions;
	size_t change_count;
	double min_latency_ms;
	double max_latency_ms;
	double sum_latency_ms;
};

struct m15_orient_sm {
	struct m15_orient_cfg cfg;
	uint64_t tick_hz;
	m15_orient_change_cb on_change;
	m15_orient_lock_cb on_lock;
	void *cb_ctx;

	enum m15_orient current;
	bool locked;
	bool is_flat;
	bool has_first_ts;
	uint64_t first_ts_ticks;
	bool has_last_ts;
	uint64_t last_ts_ticks;

	enum m15_orient pending;
	uint64_t cand_start_ticks;
	uint32_t cand_samples;

	struct m15_orient_stats stats;
};

#define M15_MAX_LOCK_SCHEDULE 32u

struct m15_lock_sched_item {
	double at_ms;
	bool lock;
};

struct m15_lock_schedule {
	size_t count;
	struct m15_lock_sched_item items[M15_MAX_LOCK_SCHEDULE];
};

struct m15_replay_report {
	int rc; /* 0=OK, 6=PARSE_ERROR, 7=EMPTY_LIST */
	char source_label[32];
	uint64_t tick_hz;
	const char *tick_hz_source;
	size_t bad_csv_lines;
	enum m15_orient final_orient;
	bool final_locked;
	struct m15_orient_stats stats;
};

const char *m15_orient_name(enum m15_orient o);
void m15_orient_default_cfg(struct m15_orient_cfg *cfg);
void m15_orient_init(struct m15_orient_sm *sm, const struct m15_orient_cfg *cfg,
		     uint64_t tick_hz, m15_orient_change_cb on_change,
		     m15_orient_lock_cb on_lock, void *cb_ctx);

/* Change lock state; always clears stale candidate so unlock re-accumulates stability */
void m15_orient_set_locked(struct m15_orient_sm *sm, bool locked,
			   uint64_t dsp_ts_ticks, int64_t host_mono_ns,
			   const char *reason);

/* Feed one accelerometer sample into the shared state machine */
void m15_orient_feed(struct m15_orient_sm *sm, uint64_t dsp_ts_ticks,
		     int64_t host_mono_ns, uint8_t status,
		     float ax, float ay, float az);

/* Parse offline lock schedule: e.g. "lock@3000,unlock@9000" */
bool m15_parse_lock_schedule(const char *spec, struct m15_lock_schedule *out);

/* Replay a T2/T3 CSV file through the exact same state machine */
int m15_orient_replay_csv(const char *path, const struct m15_orient_cfg *cfg,
			  uint64_t override_tick_hz,
			  const struct m15_lock_schedule *sched,
			  m15_orient_change_cb on_change,
			  m15_orient_lock_cb on_lock, void *cb_ctx,
			  struct m15_replay_report *rep);

#endif /* M15_ORIENT_SM_H */
