/*
 * m15_orient_sm.c - Shared 4-way physical orientation & rotation-lock state machine
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_orient_sm.h"

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

const char *m15_orient_name(enum m15_orient o)
{
	switch (o) {
	case M15_ORIENT_TOP: return "top";
	case M15_ORIENT_BOTTOM: return "bottom";
	case M15_ORIENT_LEFT: return "left";
	case M15_ORIENT_RIGHT: return "right";
	case M15_ORIENT_UNKNOWN:
	default: return "unknown";
	}
}

void m15_orient_default_cfg(struct m15_orient_cfg *cfg)
{
	if (!cfg)
		return;
	memset(cfg, 0, sizeof(*cfg));
	cfg->stable_ms = 700.0;
	cfg->min_samples = 3u;
	cfg->max_gap_ms = 250.0;
	cfg->min_g_mps2 = 7.5;
	cfg->max_g_mps2 = 12.5;
	cfg->flat_enter_deg = 65.0;
	cfg->flat_exit_deg = 55.0;
	cfg->card_enter_deg = 30.0;
	cfg->card_hold_deg = 40.0;
	cfg->min_status = 1u;
	cfg->start_locked = false;
}

static void clear_candidate(struct m15_orient_sm *sm)
{
	sm->pending = M15_ORIENT_UNKNOWN;
	sm->cand_start_ticks = 0;
	sm->cand_samples = 0;
}

static double ticks_to_ms(uint64_t ticks, uint64_t tick_hz)
{
	if (tick_hz == 0)
		tick_hz = 19200000ULL;
	return (double)ticks * 1000.0 / (double)tick_hz;
}

void m15_orient_init(struct m15_orient_sm *sm, const struct m15_orient_cfg *cfg,
		     uint64_t tick_hz, m15_orient_change_cb on_change,
		     m15_orient_lock_cb on_lock, void *cb_ctx)
{
	if (!sm)
		return;
	memset(sm, 0, sizeof(*sm));
	if (cfg)
		sm->cfg = *cfg;
	else
		m15_orient_default_cfg(&sm->cfg);
	sm->tick_hz = tick_hz > 0 ? tick_hz : 19200000ULL;
	sm->on_change = on_change;
	sm->on_lock = on_lock;
	sm->cb_ctx = cb_ctx;
	sm->current = M15_ORIENT_UNKNOWN;
	sm->locked = sm->cfg.start_locked;
	sm->is_flat = false;
	clear_candidate(sm);
}

void m15_orient_set_locked(struct m15_orient_sm *sm, bool locked,
			   uint64_t dsp_ts_ticks, int64_t host_mono_ns,
			   const char *reason)
{
	if (!sm)
		return;
	/* Always clear stale candidate on lock or unlock */
	clear_candidate(sm);
	if (sm->locked == locked)
		return;
	sm->locked = locked;
	sm->stats.lock_transitions++;

	if (sm->on_lock) {
		struct m15_orient_lock_event ev;
		double rel_ms = 0.0;

		if (sm->has_first_ts && dsp_ts_ticks >= sm->first_ts_ticks)
			rel_ms = ticks_to_ms(dsp_ts_ticks - sm->first_ts_ticks, sm->tick_hz);
		ev.locked = locked;
		ev.current = sm->current;
		ev.dsp_ts_ticks = dsp_ts_ticks;
		ev.dsp_rel_ms = rel_ms;
		ev.host_mono_ns = host_mono_ns;
		ev.reason = reason ? reason : "control";
		sm->on_lock(&ev, sm->cb_ctx);
	}
}

static enum m15_orient classify_cardinal_xy(double ax, double ay)
{
	/* Verified from M15-T2 real 6-face data (no double Android orient):
	 *   top=+Y, bottom=-Y, left=-X, right=+X
	 */
	if (fabs(ay) >= fabs(ax))
		return (ay >= 0.0) ? M15_ORIENT_TOP : M15_ORIENT_BOTTOM;
	return (ax >= 0.0) ? M15_ORIENT_RIGHT : M15_ORIENT_LEFT;
}

void m15_orient_feed(struct m15_orient_sm *sm, uint64_t dsp_ts_ticks,
		     int64_t host_mono_ns, uint8_t status,
		     float ax, float ay, float az)
{
	double dax = (double)ax, day = (double)ay, daz = (double)az;
	double g, xy, tilt_deg, card_dev_deg;
	enum m15_orient cand;

	if (!sm)
		return;
	sm->stats.total_samples++;

	/* 1. Finite check */
	if (!isfinite(ax) || !isfinite(ay) || !isfinite(az)) {
		sm->stats.reject_nonfinite++;
		clear_candidate(sm);
		return;
	}

	/* 2. Accuracy status check */
	if (status < sm->cfg.min_status) {
		sm->stats.reject_unreliable++;
		clear_candidate(sm);
		return;
	}

	/* 3. Monotonic DSP timestamp check */
	if (sm->has_last_ts && dsp_ts_ticks <= sm->last_ts_ticks) {
		sm->stats.reject_ts_nonmono++;
		clear_candidate(sm);
		return;
	}

	/* 4. Long gap detection: clear stale candidate before advancing */
	if (sm->has_last_ts) {
		double dt_ms = ticks_to_ms(dsp_ts_ticks - sm->last_ts_ticks, sm->tick_hz);
		if (dt_ms > sm->cfg.max_gap_ms) {
			sm->stats.gap_resets++;
			clear_candidate(sm);
		}
	}
	if (!sm->has_first_ts) {
		sm->has_first_ts = true;
		sm->first_ts_ticks = dsp_ts_ticks;
	}
	sm->has_last_ts = true;
	sm->last_ts_ticks = dsp_ts_ticks;

	/* 5. Rotation lock gate */
	if (sm->locked) {
		sm->stats.reject_locked++;
		clear_candidate(sm);
		return;
	}

	/* 6. Dynamic acceleration / gravity magnitude gate */
	g = sqrt(dax * dax + day * day + daz * daz);
	if (g < sm->cfg.min_g_mps2 || g > sm->cfg.max_g_mps2) {
		sm->stats.reject_dyn_accel++;
		clear_candidate(sm);
		return;
	}

	/* 7. Flat-phone tilt hysteresis gate (angle from vertical plane: 90=flat, 0=upright) */
	xy = sqrt(dax * dax + day * day);
	tilt_deg = atan2(fabs(daz), xy) * (180.0 / M_PI);
	if (sm->is_flat || sm->current == M15_ORIENT_UNKNOWN) {
		if (tilt_deg > sm->cfg.flat_exit_deg) {
			sm->is_flat = true;
			sm->stats.reject_flat++;
			clear_candidate(sm);
			return;
		}
		sm->is_flat = false;
	} else {
		if (tilt_deg >= sm->cfg.flat_enter_deg) {
			sm->is_flat = true;
			sm->stats.reject_flat++;
			clear_candidate(sm);
			return;
		}
	}

	/* 8. XY 4-way classification with near-diagonal deadzone & hysteresis */
	cand = classify_cardinal_xy(dax, day);
	{
		double mx = fabs(dax) > fabs(day) ? fabs(dax) : fabs(day);
		double mn = fabs(dax) < fabs(day) ? fabs(dax) : fabs(day);
		card_dev_deg = (mx > 1e-9) ? (atan2(mn, mx) * (180.0 / M_PI)) : 45.0;
	}

	if (cand == sm->current) {
		/* Inside hold cone of current confirmed orientation */
		if (card_dev_deg <= sm->cfg.card_hold_deg) {
			sm->stats.accepted_samples++;
			clear_candidate(sm);
			return;
		}
		/* Very close to 45 deg diagonal: clear any stale candidate, hold current */
		sm->stats.reject_diagonal++;
		clear_candidate(sm);
		return;
	}

	/* Proposing a NEW orientation (or first confirmation from unknown): require strict entry cone */
	if (card_dev_deg > sm->cfg.card_enter_deg) {
		sm->stats.reject_diagonal++;
		clear_candidate(sm);
		return;
	}

	sm->stats.accepted_samples++;

	/* 9. Time-based stability window */
	if (sm->pending != cand) {
		sm->pending = cand;
		sm->cand_start_ticks = dsp_ts_ticks;
		sm->cand_samples = 1u;
		return;
	}

	sm->cand_samples++;
	{
		double held_ms = ticks_to_ms(dsp_ts_ticks - sm->cand_start_ticks, sm->tick_hz);
		if (held_ms >= sm->cfg.stable_ms && sm->cand_samples >= sm->cfg.min_samples) {
			enum m15_orient prev = sm->current;

			sm->current = cand;
			sm->stats.change_count++;
			if (sm->stats.change_count == 1u || held_ms < sm->stats.min_latency_ms)
				sm->stats.min_latency_ms = held_ms;
			if (sm->stats.change_count == 1u || held_ms > sm->stats.max_latency_ms)
				sm->stats.max_latency_ms = held_ms;
			sm->stats.sum_latency_ms += held_ms;

			if (sm->on_change) {
				struct m15_orient_change_event ev;
				ev.seq = (uint32_t)sm->stats.change_count;
				ev.from = prev;
				ev.to = cand;
				ev.dsp_ts_ticks = dsp_ts_ticks;
				ev.dsp_rel_ms = ticks_to_ms(dsp_ts_ticks - sm->first_ts_ticks, sm->tick_hz);
				ev.host_mono_ns = host_mono_ns;
				ev.latency_ms = held_ms;
				ev.cand_samples = sm->cand_samples;
				ev.ax = ax;
				ev.ay = ay;
				ev.az = az;
				sm->on_change(&ev, sm->cb_ctx);
			}
			clear_candidate(sm);
		}
	}
}

/* ---------- Offline lock schedule parser ---------- */

static int cmp_sched_item(const void *a, const void *b)
{
	const struct m15_lock_sched_item *ia = a;
	const struct m15_lock_sched_item *ib = b;
	return (ia->at_ms > ib->at_ms) - (ia->at_ms < ib->at_ms);
}

bool m15_parse_lock_schedule(const char *spec, struct m15_lock_schedule *out)
{
	char buf[512];
	char *p, *tok;

	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	if (!spec || !*spec)
		return true;
	if (strlen(spec) >= sizeof(buf))
		return false;
	strcpy(buf, spec);

	p = buf;
	while ((tok = p) != NULL) {
		char *comma = strchr(p, ',');
		char *at;
		bool lock_val;
		char *end = NULL;
		double ms;

		if (comma) {
			*comma = '\0';
			p = comma + 1;
		} else {
			p = NULL;
		}
		if (*tok == '\0')
			continue;
		if (out->count >= M15_MAX_LOCK_SCHEDULE)
			return false;
		at = strchr(tok, '@');
		if (!at)
			return false;
		*at = '\0';
		if (strcmp(tok, "lock") == 0)
			lock_val = true;
		else if (strcmp(tok, "unlock") == 0)
			lock_val = false;
		else
			return false;

		errno = 0;
		ms = strtod(at + 1, &end);
		if (errno != 0 || !end || *end != '\0' || !isfinite(ms) || ms < 0.0)
			return false;

		out->items[out->count].at_ms = ms;
		out->items[out->count].lock = lock_val;
		out->count++;
	}

	if (out->count > 1u)
		qsort(out->items, out->count, sizeof(out->items[0]), cmp_sched_item);
	return true;
}

/* ---------- Offline CSV replay (identical state machine) ---------- */

int m15_orient_replay_csv(const char *path, const struct m15_orient_cfg *cfg,
			  uint64_t override_tick_hz,
			  const struct m15_lock_schedule *sched,
			  m15_orient_change_cb on_change,
			  m15_orient_lock_cb on_lock, void *cb_ctx,
			  struct m15_replay_report *rep)
{
	FILE *fp;
	char line[512];
	uint64_t csv_tick_hz = 0;
	uint64_t tick_hz;
	const char *tick_src = "OFFLINE_FALLBACK_19200000";
	struct m15_orient_sm sm;
	bool sm_ready = false;
	bool has_t0 = false;
	uint64_t t0_ticks = 0;
	size_t sched_idx = 0;
	size_t data_lines = 0;

	if (!path || !rep)
		return 1;
	memset(rep, 0, sizeof(*rep));
	snprintf(rep->source_label, sizeof(rep->source_label), "REPLAY");

	fp = fopen(path, "r");
	if (!fp) {
		rep->rc = 3; /* TRANSPORT / IO */
		return rep->rc;
	}

	while (fgets(line, sizeof(line), fp)) {
		if (line[0] == '#') {
			const char *tk = strstr(line, " tick_hz=");
			if (tk) {
				unsigned long long v = strtoull(tk + 9, NULL, 10);
				if (v > 0)
					csv_tick_hz = (uint64_t)v;
			}
			if (strncmp(line, "# source=", 9) == 0) {
				char tmp[32];
				if (sscanf(line + 9, "%31s", tmp) == 1)
					snprintf(rep->source_label, sizeof(rep->source_label), "%s", tmp);
			}
			continue;
		}
		if (strncmp(line, "sample_idx,", 11) == 0 || line[0] == '\n' || line[0] == '\r')
			continue;

		if (!sm_ready) {
			if (override_tick_hz > 0) {
				tick_hz = override_tick_hz;
				tick_src = "CLI_OVERRIDE";
			} else if (csv_tick_hz > 0) {
				tick_hz = csv_tick_hz;
				tick_src = "CSV_HEADER";
			} else {
				tick_hz = 19200000ULL;
				tick_src = "OFFLINE_FALLBACK_19200000";
			}
			rep->tick_hz = tick_hz;
			rep->tick_hz_source = tick_src;
			m15_orient_init(&sm, cfg, tick_hz, on_change, on_lock, cb_ctx);
			sm_ready = true;
		}

		unsigned int sidx = 0, bseq = 0, bidx = 0, blen = 0, st = 0;
		uint64_t dsp_ts = 0;
		int64_t host_ns = 0;
		double dsp_rel = 0.0, host_rel = 0.0, ax = 0.0, ay = 0.0, az = 0.0, nm = 0.0;
		int matched = sscanf(line,
				     "%u,%u,%u,%u,%" SCNu64 ",%lf,%" SCNd64 ",%lf,%u,%lf,%lf,%lf,%lf",
				     &sidx, &bseq, &bidx, &blen, &dsp_ts, &dsp_rel,
				     &host_ns, &host_rel, &st, &ax, &ay, &az, &nm);
		if (matched < 12) {
			rep->bad_csv_lines++;
			/* Clear stale candidate on corrupted input row */
			clear_candidate(&sm);
			continue;
		}
		data_lines++;

		if (!has_t0) {
			has_t0 = true;
			t0_ticks = dsp_ts;
		}

		/* Apply any scheduled lock/unlock events up to this sample's relative DSP timestamp */
		if (sched && sched_idx < sched->count) {
			double rel_ms = (dsp_ts >= t0_ticks)
						? ticks_to_ms(dsp_ts - t0_ticks, sm.tick_hz)
						: 0.0;
			while (sched_idx < sched->count && sched->items[sched_idx].at_ms <= rel_ms) {
				m15_orient_set_locked(&sm, sched->items[sched_idx].lock,
						      dsp_ts, host_ns, "schedule");
				sched_idx++;
			}
		}

		m15_orient_feed(&sm, dsp_ts, host_ns, (uint8_t)st,
				(float)ax, (float)ay, (float)az);
	}
	fclose(fp);

	if (!sm_ready) {
		rep->rc = (rep->bad_csv_lines > 0) ? 6 : 7;
		return rep->rc;
	}

	/* Apply any remaining scheduled events at end of stream if timestamps never reached them? No, keep faithful to stream time. */
	rep->final_orient = sm.current;
	rep->final_locked = sm.locked;
	rep->stats = sm.stats;
	if (data_lines == 0)
		rep->rc = (rep->bad_csv_lines > 0) ? 6 : 7;
	else
		rep->rc = 0;
	return rep->rc;
}
