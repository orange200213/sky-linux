/*
 * m15_mag_core.h - Bounded streaming SSC QMC630x magnetometer sampler & offline analyzer
 *
 * M15-T4-B:
 *   - Subscribes ONLY to physical datatype="mag" (NEVER mag_cal, accel, or other streams).
 *   - Dynamically discovers QRTR SNS_CLIENT_SVC (400/1) and unique mag SUID, and gates on
 *     NAME=qmc630x, VENDOR=QST, TYPE=mag, AVAILABLE=true, PHYSICAL_SENSOR=true,
 *     STREAM_TYPE=0 (STREAMING), API=sns_mag.proto, and requested rate in RATES (default 20 Hz).
 *   - Preserves all 3..8 event floats (exact per-index isfinite(), %.9g precision, real 0 vs NA
 *     vs UNRECORDED; never allows missing data0..data2; never names tail items bias/cal).
 *   - Preserves raw axes without duplicating SSC (+y,+x,-z) orient transform; no scaling.
 *   - Every subscribed exit path attempts DISABLE_REQ(10) + bounded ACK + drain + DEL_LOOKUP + close;
 *     release failure NEVER reports rc=0 (returns M15M_RC_RELEASE_FAIL).
 *   - Stratified verdicts strictly separating ACK, sampling, reliable filtering (status>=min_status,
 *     default 1; status==0 UNRELIABLE never passes), unit basis, calibration (UNKNOWN), and
 *     adaptive noise/resolution-referenced 3-axis rotation/tilt/return repeatability.
 */
#ifndef M15_MAG_CORE_H
#define M15_MAG_CORE_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define M15M_QRTR_PORT_CTRL 0xfffffffeu
#define M15M_QRTR_CTRL_PKT_SIZE 20u

enum m15m_qrtr_cmd {
	M15M_QRTR_CMD_NEW_SERVER = 4,
	M15M_QRTR_CMD_DEL_SERVER = 5,
	M15M_QRTR_CMD_NEW_LOOKUP = 10,
	M15M_QRTR_CMD_DEL_LOOKUP = 11,
};

struct m15m_qrtr_sockaddr {
	unsigned short sq_family;
	uint32_t sq_node;
	uint32_t sq_port;
};

#define M15M_QMI_HDR_SIZE 7u
#define M15M_QMI_TYPE_REQUEST 0x00u
#define M15M_QMI_TYPE_RESPONSE 0x02u
#define M15M_QMI_TYPE_INDICATION 0x04u

#define M15M_SNS_CLIENT_SVC_ID 400u
#define M15M_SNS_CLIENT_SVC_VER 1u
#define M15M_SNS_CLIENT_REQ_V01 0x0020u
#define M15M_SNS_CLIENT_RESP_V01 0x0020u
#define M15M_SNS_CLIENT_REPORT_IND_V01 0x0021u
#define M15M_SNS_CLIENT_JUMBO_REPORT_IND_V01 0x0022u

#define M15M_SNS_MAX_PAYLOAD_V01 1000u
#define M15M_SNS_MAX_JUMBO_PAYLOAD_V01 62000u
#define M15M_RECV_BUF_SIZE 65536u

#define M15M_SUID_LOOKUP_LOW UINT64_C(0xabababababababab)
#define M15M_SUID_LOOKUP_HIGH UINT64_C(0xabababababababab)
#define M15M_SNS_STD_MSGID_ATTR_REQ 1u
#define M15M_SNS_CLIENT_MSGID_DISABLE_REQ 10u
#define M15M_SNS_STD_MSGID_ATTR_EVENT 128u
#define M15M_SNS_STD_MSGID_ERROR_EVENT 130u
#define M15M_SNS_SUID_MSGID_REQ 512u
#define M15M_SNS_STD_SENSOR_MSGID_CONFIG 513u
#define M15M_SNS_SUID_MSGID_EVENT 768u
#define M15M_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT 768u
#define M15M_SNS_STD_SENSOR_MSGID_EVENT 1025u

/* Strict T4-B bounds */
#define M15M_MIN_DATA_FLOATS 3u
#define M15M_MAX_DATA_FLOATS 8u
#define M15M_MAX_RATES 16u
#define M15M_MIN_DURATION_MS 1000
#define M15M_MAX_DURATION_MS 180000
#define M15M_MIN_EVENTS 1u
#define M15M_MAX_EVENTS 10000u
#define M15M_MIN_TIMEOUT_MS 100
#define M15M_MAX_TIMEOUT_MS 10000
#define M15M_MIN_IDLE_MS 200
#define M15M_MAX_IDLE_MS 10000
#define M15M_MAX_DRAIN_MS 2000
#define M15M_MAX_MARKERS 128u
#define M15M_NUM_REQ_POSES 8u

enum m15m_rc {
	M15M_RC_OK = 0,
	M15M_RC_USAGE = 1,
	M15M_RC_NO_SERVICE = 2,
	M15M_RC_TRANSPORT = 3,
	M15M_RC_TIMEOUT = 4,
	M15M_RC_REMOTE_REJECT = 5,
	M15M_RC_PARSE_ERROR = 6,
	M15M_RC_EMPTY_LIST = 7,
	M15M_RC_TARGET_MISMATCH = 8,
	M15M_RC_INTERRUPTED = 9,
	M15M_RC_ANALYSIS_FAIL = 10,
	M15M_RC_RELEASE_FAIL = 11,
};

enum m15m_meta_state {
	M15M_META_UNVERIFIED = 0,
	M15M_META_LIVE_OBSERVED_YES,
	M15M_META_LIVE_OBSERVED_NO,
	M15M_META_CSV_HEADER_YES,
	M15M_META_CSV_HEADER_NO,
};

struct m15m_suid {
	uint64_t low;
	uint64_t high;
};

struct m15m_endpoint {
	uint32_t service;
	uint32_t raw_instance;
	uint32_t node;
	uint32_t port;
};

struct m15m_transport {
	void *ctx;
	uint32_t local_node;
	uint32_t local_port;
	uint64_t tick_hz;
	const char *tick_hz_source;
	int (*send_pkt)(void *ctx, const struct m15m_qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len);
	ssize_t (*recv_pkt)(void *ctx, struct m15m_qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms);
	int64_t (*now_ns)(void *ctx);
	int (*close_fn)(void *ctx);
};

struct m15m_target {
	struct m15m_suid suid;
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
	size_t rates_count;
	float rates[M15M_MAX_RATES];
	bool has_range;
	float range[2];
	bool has_resolution;
	float resolution;
	bool has_fifo_size;
	int64_t fifo_size;
	char mismatch_reason[192];
};

struct m15m_sample {
	uint32_t seq;
	uint32_t batch_seq;
	uint32_t batch_idx;
	uint32_t batch_len;
	uint64_t dsp_ts_ticks;
	int64_t host_mono_ns;
	uint8_t status;
	uint8_t data_count;   /* Actual float count in event (3..8) */
	uint8_t present_mask; /* Bit k=1 iff data[k] was actually recorded */
	float data[M15M_MAX_DATA_FLOATS];
};

struct m15m_marker {
	uint32_t seq;
	int64_t host_mono_ns;
	double host_rel_ms;
	char label[48];
};

struct m15m_live_opts {
	float rate_hz;
	int duration_ms;
	size_t max_events;
	int lookup_timeout_ms;
	int first_timeout_ms;
	int idle_timeout_ms;
	int disable_timeout_ms;
	int drain_ms;
	uint8_t min_status; /* Default 1 (reject 0=UNRELIABLE in reliable count) */
	const char *marker_file;
	const char *csv_path;
	bool verbose;
	volatile sig_atomic_t *stop_flag;
};

struct m15m_release_info {
	bool subscribed;
	bool disable_attempted;
	bool disable_got_resp;
	uint16_t disable_qmi_res;
	uint32_t disable_sns_res;
	size_t post_disable_trailing;
	bool del_lookup_sent;
	bool socket_closed;
	bool release_ok;
	int stop_signal;
};

struct m15m_axis_stats {
	double median;
	double mean;
	double std;
	double mad_sigma;
	double min_v;
	double max_v;
	double span;
};

struct m15m_summary {
	enum m15m_rc rc;
	int csv_version;
	char source_label[32];
	char unit_basis[48];
	char cal_verdict[64];
	float req_rate_hz;
	float resolution_hint;
	uint8_t min_status;

	struct m15m_endpoint endpoint;
	bool has_endpoint;
	struct m15m_target target;
	struct m15m_release_info release;

	/* Strictly separated verification layers */
	enum m15m_meta_state ack_state;
	enum m15m_meta_state unit_state;
	bool ack_ok;
	bool data_received;
	bool reliable_received;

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
	bool hit_idle_timeout;

	uint64_t tick_hz;
	const char *tick_hz_source;
	double observed_tick_hz;
	double tick_err_pct;

	size_t valid_events;
	size_t reliable_events;
	size_t high_accuracy_events;
	size_t bad_len_events;
	size_t nonfinite_events;
	size_t bad_csv_lines;
	size_t unrecorded_tail_events;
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
	double effective_rate_hz;
	double gap_min_ms;
	double gap_med_ms;
	double gap_max_ms;
	size_t long_gap_count;

	bool stats_reliable_only;
	struct m15m_axis_stats axis[3];
	struct m15m_axis_stats norm;
};

struct m15m_rot_opts {
	uint8_t min_status;       /* Default 1 (1..3, never 0) */
	int trim_start_ms;        /* Default 300 */
	int stable_win_ms;        /* Default 2500 */
	int trim_end_ms;          /* Default 500 */
	size_t min_seg_samples;   /* Default 20 */
	double k_sigma;           /* Default 10.0 */
	double k_res;             /* Default 20.0 */
	double resolution_override; /* <=0 means use CSV header or 0.1 */
	double ret_span_frac;     /* Default 0.30 */
};

struct m15m_pose_stat {
	char expected_label[24];
	bool found;
	double marker_ms;
	double win_start_ms;
	double win_end_ms;
	size_t n_total;
	size_t n_reliable;
	double med[3];
	double std[3];
	double mad_sigma[3];
	double norm_med;
	bool enough_samples;
};

struct m15m_rotation_report {
	bool pass;
	int csv_version;
	char source_label[32];
	char unit_basis[48];
	char cal_verdict[64];
	enum m15m_meta_state ack_state;
	enum m15m_meta_state unit_state;
	uint8_t min_status;
	double resolution_used;
	bool data_received;
	bool reliable_received;
	bool relative_3axis_ok;

	size_t total_samples;
	size_t reliable_samples;
	size_t status_counts[4];
	size_t total_markers;
	size_t bad_csv_lines;
	size_t nonfinite_events;
	size_t unrecorded_tail_events;
	size_t ts_backward_count;
	size_t host_ts_backward_count;

	bool poses_complete;
	bool poses_order_ok;
	struct m15m_pose_stat poses[M15M_NUM_REQ_POSES];

	/* Adaptive thresholds from flat_0 static noise & resolution */
	double noise_sigma[3];
	double thr[3];

	/* Per-axis spans and checks */
	double horiz_span[3];
	double horiz_opp_diff[3];
	int horiz_active_axes;
	int horiz_opp_active_axes;
	bool horiz_ok;

	int z_axis_idx;
	double tilt_z_span;
	double all_span[3];
	bool tilt_ok;

	double max_horiz_excursion;
	double full_3d_span;
	double ret_tol;
	double flat_ret_err;
	double final_ret_err;
	bool return_ok;

	char verdict[224];
};

/* Helpers */
const char *m15m_rc_name(enum m15m_rc rc);
const char *m15m_status_name(uint8_t st);
const char *m15m_meta_state_name(enum m15m_meta_state st);
uint64_t m15m_detect_tick_hz(const char **out_source);
bool m15m_is_allowed_rate(float rate_hz);
void m15m_default_rot_opts(struct m15m_rot_opts *opts);

/* Low-level wire builders (also used by unit tests) */
void m15m_build_qrtr_ctrl(uint8_t out[M15M_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			  uint32_t service, uint32_t instance, uint32_t node, uint32_t port);
int m15m_build_qmi_req(uint16_t txn, const uint8_t *pb, size_t pb_len,
		       uint8_t *out, size_t cap, size_t *out_len);
int m15m_encode_mag_config_req_pb(const struct m15m_suid *suid, float rate_hz,
				  uint8_t *out, size_t cap, size_t *out_len);
int m15m_encode_disable_req_pb(const struct m15m_suid *suid,
			       uint8_t *out, size_t cap, size_t *out_len);

/* Real AF_QIPCRTR transport */
int m15m_open_qrtr_transport(struct m15m_transport *tr);
int m15m_close_transport(struct m15m_transport *tr);

/* Dynamic discovery & QMC630x attribute gate */
enum m15m_rc m15m_discover_and_verify_mag(struct m15m_transport *tr_suid,
					  struct m15m_transport *tr_attr,
					  int timeout_ms, float req_rate_hz,
					  struct m15m_endpoint *out_ep,
					  struct m15m_target *out_target);

/* Bounded streaming live capture (closes tr via close_fn or finalizes release) */
enum m15m_rc m15m_capture_mag_stream(struct m15m_transport *tr,
				     const struct m15m_target *target,
				     const struct m15m_live_opts *opts,
				     struct m15m_sample *samples, size_t *out_samples,
				     struct m15m_marker *markers, size_t *out_markers,
				     struct m15m_summary *summary);

/* CSV v1 writer/reader & offline analysis */
int m15m_write_csv(const char *path, const struct m15m_summary *s,
		   const struct m15m_sample *samples, size_t n_samples,
		   const struct m15m_marker *markers, size_t n_markers);

int m15m_read_csv_samples(const char *path, struct m15m_sample *samples, size_t max_s,
			  size_t *out_s, struct m15m_marker *markers, size_t max_m,
			  size_t *out_m, int *out_csv_version, size_t *out_unrecorded_tail,
			  size_t *out_bad_lines, size_t *out_nonfinite);

enum m15m_rc m15m_replay_csv(const char *path, uint64_t override_tick_hz,
			     uint8_t min_status, struct m15m_summary *summary);

enum m15m_rc m15m_analyze_rotation_csv(const char *path, const struct m15m_rot_opts *opts,
				       struct m15m_rotation_report *report);

void m15m_print_summary(const struct m15m_summary *s);
void m15m_print_rotation_report(const struct m15m_rotation_report *r);

#endif /* M15_MAG_CORE_H */
