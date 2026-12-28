/*
 * m15_als_core.h - Bounded ON_CHANGE SSC BU27030 ambient_light sampler & offline analyzer
 *
 * M15-T4-A-R1:
 *   - Preserves all 1..8 event floats with exact per-index finiteness validation
 *     and %.9g IEEE-754 round-trip precision in CSV v2 (compatible with legacy CSV v1
 *     without zero-padding unrecorded tail columns).
 *   - Preserves status 0..3 for diagnostics while requiring status==3 (ACCURACY_HIGH)
 *     for baseline, dark drop, and bright recovery evidence in --analyze-cycles.
 *   - Never silently passes on zero valid data, bad/out-of-range CSV lines, non-finite
 *     values, backward timestamps, missing pre-cover baselines, or missing/out-of-order markers.
 *   - Removes 999x zero-denominator placeholder; honestly separates live vs header-claimed
 *     metadata (source, ACK, unit basis, relative cycles).
 */
#ifndef M15_ALS_CORE_H
#define M15_ALS_CORE_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define M15A_QRTR_PORT_CTRL 0xfffffffeu
#define M15A_QRTR_CTRL_PKT_SIZE 20u

enum m15a_qrtr_cmd {
	M15A_QRTR_CMD_NEW_SERVER = 4,
	M15A_QRTR_CMD_DEL_SERVER = 5,
	M15A_QRTR_CMD_NEW_LOOKUP = 10,
	M15A_QRTR_CMD_DEL_LOOKUP = 11,
};

struct m15a_qrtr_sockaddr {
	unsigned short sq_family;
	uint32_t sq_node;
	uint32_t sq_port;
};

#define M15A_QMI_HDR_SIZE 7u
#define M15A_QMI_TYPE_REQUEST 0x00u
#define M15A_QMI_TYPE_RESPONSE 0x02u
#define M15A_QMI_TYPE_INDICATION 0x04u

#define M15A_SNS_CLIENT_SVC_ID 400u
#define M15A_SNS_CLIENT_SVC_VER 1u
#define M15A_SNS_CLIENT_REQ_V01 0x0020u
#define M15A_SNS_CLIENT_RESP_V01 0x0020u
#define M15A_SNS_CLIENT_REPORT_IND_V01 0x0021u
#define M15A_SNS_CLIENT_JUMBO_REPORT_IND_V01 0x0022u

#define M15A_SNS_MAX_PAYLOAD_V01 1000u
#define M15A_SNS_MAX_JUMBO_PAYLOAD_V01 62000u
#define M15A_RECV_BUF_SIZE 65536u

#define M15A_SUID_LOOKUP_LOW 0xababababababababULL
#define M15A_SUID_LOOKUP_HIGH 0xababababababababULL
#define M15A_SNS_STD_MSGID_ATTR_REQ 1u
#define M15A_SNS_CLIENT_MSGID_DISABLE_REQ 10u
#define M15A_SNS_STD_MSGID_ATTR_EVENT 128u
#define M15A_SNS_STD_MSGID_ERROR_EVENT 130u
#define M15A_SNS_SUID_MSGID_REQ 512u
#define M15A_SNS_STD_SENSOR_MSGID_ON_CHANGE_CFG 514u
#define M15A_SNS_SUID_MSGID_EVENT 768u
#define M15A_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT 768u
#define M15A_SNS_STD_SENSOR_MSGID_EVENT 1025u

/* Strict T4-A bounds */
#define M15A_MAX_DATA_FLOATS 8u
#define M15A_MIN_DURATION_MS 1000
#define M15A_MAX_DURATION_MS 180000
#define M15A_MIN_EVENTS 1u
#define M15A_MAX_EVENTS 5000u
#define M15A_MIN_TIMEOUT_MS 100
#define M15A_MAX_TIMEOUT_MS 10000
#define M15A_MAX_DRAIN_MS 2000
#define M15A_MAX_MARKERS 128u
#define M15A_MAX_CYCLES 16u

enum m15a_rc {
	M15A_RC_OK = 0,
	M15A_RC_USAGE = 1,
	M15A_RC_NO_SERVICE = 2,
	M15A_RC_TRANSPORT = 3,
	M15A_RC_TIMEOUT = 4,
	M15A_RC_REMOTE_REJECT = 5,
	M15A_RC_PARSE_ERROR = 6,
	M15A_RC_EMPTY_LIST = 7,
	M15A_RC_TARGET_MISMATCH = 8,
	M15A_RC_INTERRUPTED = 9,
	M15A_RC_ANALYSIS_FAIL = 10,
};

enum m15a_meta_state {
	M15A_META_UNVERIFIED = 0,
	M15A_META_LIVE_OBSERVED_YES,
	M15A_META_LIVE_OBSERVED_NO,
	M15A_META_CSV_HEADER_YES,
	M15A_META_CSV_HEADER_NO,
};

struct m15a_suid {
	uint64_t low;
	uint64_t high;
};

struct m15a_endpoint {
	uint32_t service;
	uint32_t raw_instance;
	uint32_t node;
	uint32_t port;
};

struct m15a_transport {
	void *ctx;
	uint32_t local_node;
	uint32_t local_port;
	uint64_t tick_hz;
	const char *tick_hz_source;
	int (*send_pkt)(void *ctx, const struct m15a_qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len);
	ssize_t (*recv_pkt)(void *ctx, struct m15a_qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms);
	int64_t (*now_ns)(void *ctx);
	void (*close_fn)(void *ctx);
};

struct m15a_target {
	struct m15a_suid suid;
	char name[64];
	char vendor[64];
	char type[64];
	char api[64];
	bool has_available;
	bool available;
	bool has_stream_type;
	int64_t stream_type;
	bool has_physical_sensor;
	bool physical_sensor;
	bool has_dri;
	bool dri;
	bool has_range;
	float range[2];
	bool has_resolution;
	float resolution;
	char mismatch_reason[160];
};

struct m15a_sample {
	uint32_t seq;
	uint32_t batch_seq;
	uint32_t batch_idx;
	uint32_t batch_len;
	uint64_t dsp_ts_ticks;
	int64_t host_mono_ns;
	uint8_t status;
	uint8_t data_count;    /* Number of floats reported by event (1..8) */
	uint8_t present_mask;  /* Bit k=1 iff data[k] was actually recorded */
	float data[M15A_MAX_DATA_FLOATS];
};

struct m15a_marker {
	uint32_t seq;
	int64_t host_mono_ns;
	double host_rel_ms;
	char label[48];
};

struct m15a_live_opts {
	int duration_ms;
	size_t max_events;
	int lookup_timeout_ms;
	int first_timeout_ms;
	int disable_timeout_ms;
	int drain_ms;
	const char *marker_file;
	const char *csv_path;
	bool verbose;
	volatile sig_atomic_t *stop_flag;
};

struct m15a_release_info {
	bool disable_attempted;
	bool disable_got_resp;
	uint16_t disable_qmi_res;
	uint32_t disable_sns_res;
	size_t post_disable_trailing;
	bool del_lookup_sent;
	bool socket_closed;
	int stop_signal;
};

struct m15a_summary {
	enum m15a_rc rc;
	int csv_version; /* 0=live/unknown, 1=legacy v1, 2=v2 */
	char source_label[32];
	char unit_basis[48];
	struct m15a_endpoint endpoint;
	bool has_endpoint;
	struct m15a_target target;
	struct m15a_release_info release;

	/* Strictly separated verification layers */
	enum m15a_meta_state ack_state;
	enum m15a_meta_state unit_state;
	bool ack_ok;
	bool data_received;
	bool high_acc_received;

	uint16_t cfg_qmi_res;
	uint32_t cfg_sns_res;
	uint64_t client_id;
	bool phys_cfg_seen;
	float phys_sample_rate;
	char phys_op_mode[64];

	bool got_error_event;
	uint64_t error_code;
	bool del_server_seen;
	bool hit_event_limit;

	uint64_t tick_hz;
	const char *tick_hz_source;

	size_t valid_events;
	size_t high_accuracy_events;
	size_t bad_len_events;
	size_t nonfinite_events;
	size_t bad_csv_lines;
	size_t unrecorded_tail_events; /* Legacy v1 rows where data_count > 3 omitted tail */
	uint8_t min_data_count;
	uint8_t max_data_count;
	size_t ignored_packets;
	size_t ignored_events;
	size_t qmi_batches;
	size_t marker_count;
	size_t status_counts[4];

	size_t ts_backward_count;
	size_t ts_duplicate_count;
	size_t host_ts_backward_count;

	double first_event_ms;
	double session_elapsed_ms;
	double steady_silence_max_ms;

	/* Computed over status==3 if available, else all valid (labeled explicitly) */
	bool lux_stats_high_acc_only;
	double initial_lux;
	double final_lux;
	double min_lux;
	double max_lux;
	double relative_span_lux;
	bool ratio_computable;
	double relative_ratio;
};

struct m15a_cycle_stat {
	uint32_t cycle_idx;
	char cover_label[48];
	char uncover_label[48];
	double cover_ms;
	double uncover_ms;
	bool has_baseline;
	double base_lux;
	double dark_min_lux;
	double bright_max_lux;
	double drop_lux;
	bool drop_ratio_computable;
	double drop_ratio;
	bool recover_ratio_computable;
	double recover_ratio;
	bool cover_responded;
	double cover_latency_ms;
	bool uncover_responded;
	double uncover_latency_ms;
	bool pass;
	char fail_reason[128];
};

struct m15a_cycles_report {
	bool pass;
	int csv_version;
	char source_label[32];
	char unit_basis[48];
	enum m15a_meta_state ack_state;
	enum m15a_meta_state unit_state;
	bool data_received;
	bool high_acc_received;
	bool relative_cycles_ok;
	size_t total_samples;
	size_t high_acc_samples;
	size_t status_counts[4];
	size_t total_markers;
	size_t bad_csv_lines;
	size_t nonfinite_events;
	size_t unrecorded_tail_events;
	size_t ts_backward_count;
	size_t host_ts_backward_count;
	size_t cycle_count;
	size_t passed_cycles;
	bool order_ok;
	struct m15a_cycle_stat cycles[M15A_MAX_CYCLES];
	char verdict[192];
};

/* Helpers */
const char *m15a_rc_name(enum m15a_rc rc);
const char *m15a_status_name(uint8_t st);
const char *m15a_meta_state_name(enum m15a_meta_state st);
uint64_t m15a_detect_tick_hz(const char **out_source);

/* Low-level wire builders (also used by unit tests) */
void m15a_build_qrtr_ctrl(uint8_t out[M15A_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			  uint32_t service, uint32_t instance, uint32_t node, uint32_t port);
int m15a_build_qmi_req(uint16_t txn, const uint8_t *pb, size_t pb_len,
		       uint8_t *out, size_t cap, size_t *out_len);
int m15a_encode_on_change_req_pb(const struct m15a_suid *suid,
				 uint8_t *out, size_t cap, size_t *out_len);
int m15a_encode_disable_req_pb(const struct m15a_suid *suid,
			       uint8_t *out, size_t cap, size_t *out_len);

/* Real AF_QIPCRTR transport */
int m15a_open_qrtr_transport(struct m15a_transport *tr);
void m15a_close_transport(struct m15a_transport *tr);

/* Dynamic discovery & BU27030 attribute gate */
enum m15a_rc m15a_discover_and_verify_als(struct m15a_transport *tr_suid,
					  struct m15a_transport *tr_attr,
					  int timeout_ms,
					  struct m15a_endpoint *out_ep,
					  struct m15a_target *out_target);

/* Bounded ON_CHANGE live capture */
enum m15a_rc m15a_capture_als_stream(struct m15a_transport *tr,
				     const struct m15a_target *target,
				     const struct m15a_live_opts *opts,
				     struct m15a_sample *samples, size_t *out_samples,
				     struct m15a_marker *markers, size_t *out_markers,
				     struct m15a_summary *summary);

/* CSV v2 writer (and v1+v2 reader) & offline analysis */
int m15a_write_csv(const char *path, const struct m15a_summary *s,
		   const struct m15a_sample *samples, size_t n_samples,
		   const struct m15a_marker *markers, size_t n_markers);

int m15a_read_csv_samples(const char *path, struct m15a_sample *samples, size_t max_s,
			  size_t *out_s, struct m15a_marker *markers, size_t max_m,
			  size_t *out_m, int *out_csv_version, size_t *out_unrecorded_tail,
			  size_t *out_bad_lines, size_t *out_nonfinite);

enum m15a_rc m15a_replay_csv(const char *path, uint64_t override_tick_hz,
			     struct m15a_summary *summary);

enum m15a_rc m15a_analyze_cycles_csv(const char *path, size_t min_cycles,
				     double min_drop_ratio, double min_recover_ratio,
				     struct m15a_cycles_report *report);

void m15a_print_summary(const struct m15a_summary *s);
void m15a_print_cycles_report(const struct m15a_cycles_report *r);

#endif /* M15_ALS_CORE_H */
