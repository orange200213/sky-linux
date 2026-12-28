/*
 * m15_accel_core.h - Bounded 25 Hz SSC BMA4xy accelerometer sampler & offline analyzer
 *
 * Byte-verified against device offline libraries (libsnsapi.so, libssc.so, sensors.ssc.so):
 *   - SNS_CLIENT_SVC (service 0x190, ver 1), QMI 0x0020 / 0x0021 / 0x0022
 *   - SNS_SUID_REQ (512) / EVENT (768), SNS_STD_ATTR_REQ (1) / EVENT (128)
 *   - SNS_STD_SENSOR_CONFIG (513), PHYSICAL_CONFIG_EVENT (768), SENSOR_EVENT (1025)
 *   - SNS_STD_ERROR_EVENT (130), SNS_CLIENT_DISABLE_REQ (10)
 *   - Timebase: ARM64 cntfrq_el0 / QTimer ticks (read dynamically on AArch64)
 *
 * Never hardcodes SUID, QRTR port, sample units, or Android orient matrix.
 */
#ifndef M15_ACCEL_CORE_H
#define M15_ACCEL_CORE_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define M15_QRTR_PORT_CTRL 0xfffffffeu
#define M15_QRTR_CTRL_PKT_SIZE 20u

enum m15_qrtr_cmd {
	M15_QRTR_CMD_NEW_SERVER = 4,
	M15_QRTR_CMD_DEL_SERVER = 5,
	M15_QRTR_CMD_NEW_LOOKUP = 10,
	M15_QRTR_CMD_DEL_LOOKUP = 11,
};

struct m15_qrtr_sockaddr {
	unsigned short sq_family;
	uint32_t sq_node;
	uint32_t sq_port;
};

/* QMI & SNS_CLIENT_SVC constants */
#define M15_QMI_HDR_SIZE 7u
#define M15_QMI_TYPE_REQUEST 0x00u
#define M15_QMI_TYPE_RESPONSE 0x02u
#define M15_QMI_TYPE_INDICATION 0x04u

#define M15_SNS_CLIENT_SVC_ID 400u
#define M15_SNS_CLIENT_SVC_VER 1u
#define M15_SNS_CLIENT_REQ_V01 0x0020u
#define M15_SNS_CLIENT_RESP_V01 0x0020u
#define M15_SNS_CLIENT_REPORT_IND_V01 0x0021u
#define M15_SNS_CLIENT_JUMBO_REPORT_IND_V01 0x0022u

#define M15_SNS_MAX_PAYLOAD_V01 1000u
#define M15_SNS_MAX_JUMBO_PAYLOAD_V01 62000u
#define M15_RECV_BUF_SIZE 65536u

/* Verified SSC message IDs */
#define M15_SUID_LOOKUP_LOW 0xababababababababULL
#define M15_SUID_LOOKUP_HIGH 0xababababababababULL

#define M15_SNS_STD_MSGID_ATTR_REQ 1u
#define M15_SNS_CLIENT_MSGID_DISABLE_REQ 10u
#define M15_SNS_STD_MSGID_ATTR_EVENT 128u
#define M15_SNS_STD_MSGID_ERROR_EVENT 130u
#define M15_SNS_SUID_MSGID_REQ 512u
#define M15_SNS_STD_SENSOR_MSGID_CONFIG 513u
#define M15_SNS_SUID_MSGID_EVENT 768u
#define M15_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT 768u
#define M15_SNS_STD_SENSOR_MSGID_EVENT 1025u

#define M15_SNS_PROC_APSS 1u
#define M15_SNS_DELIVERY_WAKEUP 0u

/* Strict T2 bounds */
#define M15_ACCEL_ALLOWED_RATE_HZ 25.0f
#define M15_ACCEL_MIN_DURATION_MS 500
#define M15_ACCEL_MAX_DURATION_MS 120000
#define M15_ACCEL_MIN_SAMPLES 1u
#define M15_ACCEL_MAX_SAMPLES 10000u
#define M15_ACCEL_MIN_TIMEOUT_MS 100
#define M15_ACCEL_MAX_TIMEOUT_MS 10000
#define M15_ACCEL_MAX_DRAIN_MS 2000

/* Exit codes (0..7 aligned with m15-ssc-probe & m15-ssc-discovery) */
enum m15_accel_rc {
	M15_RC_OK = 0,
	M15_RC_USAGE = 1,
	M15_RC_NO_SERVICE = 2,
	M15_RC_TRANSPORT = 3,
	M15_RC_TIMEOUT = 4,
	M15_RC_REMOTE_REJECT = 5,
	M15_RC_PARSE_ERROR = 6,
	M15_RC_EMPTY_LIST = 7,
	M15_RC_TARGET_MISMATCH = 8,
	M15_RC_INTERRUPTED = 9,
	M15_RC_ANALYSIS_FAIL = 10,
};

struct m15_suid {
	uint64_t low;
	uint64_t high;
};

struct m15_endpoint {
	uint32_t service;
	uint32_t raw_instance;
	uint32_t version;
	uint32_t instance;
	uint32_t node;
	uint32_t port;
};

struct m15_accel_transport {
	void *ctx;
	uint32_t local_node;
	uint32_t local_port;
	uint64_t tick_hz;
	const char *tick_hz_source;
	int (*send_pkt)(void *ctx, const struct m15_qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len);
	ssize_t (*recv_pkt)(void *ctx, struct m15_qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms);
	int64_t (*now_ns)(void *ctx);
	void (*close_fn)(void *ctx);
};

struct m15_accel_target {
	struct m15_suid suid;
	char name[64];
	char vendor[64];
	char type[64];
	bool has_available;
	bool available;
	bool has_physical_sensor;
	bool physical_sensor;
	bool supports_25hz;
	bool has_dri;
	bool dri;
	bool has_stream_type;
	int64_t stream_type;
	bool has_rigid_body;
	int64_t rigid_body;
	bool has_selected_range;
	float selected_range[2];
	bool has_selected_resolution;
	float selected_resolution;
	char mismatch_reason[160];
};

struct m15_phys_cfg {
	bool received;
	uint64_t dsp_ts_ticks;
	int64_t host_mono_ns;
	bool has_sample_rate;
	float sample_rate;
	bool has_water_mark;
	uint32_t water_mark;
	size_t range_count;
	float range[2];
	bool has_resolution;
	float resolution;
	bool has_op_mode;
	char op_mode[64];
	bool has_active_current;
	uint32_t active_current;
	bool has_sync;
	bool stream_is_synchronous;
	bool has_dri;
	bool dri_enabled;
	bool has_dae_wm;
	uint32_t dae_watermark;
	bool has_sync_anchor;
	uint64_t sync_ts_anchor;
};

struct m15_accel_sample {
	uint32_t sample_idx;
	uint32_t batch_seq;
	uint32_t batch_idx;
	uint32_t batch_len;
	uint64_t dsp_ts_ticks;
	int64_t host_mono_ns;
	uint8_t status;
	float ax;
	float ay;
	float az;
};

struct m15_capture_opts {
	float rate_hz;
	int duration_ms;
	size_t max_samples;
	int lookup_timeout_ms;
	int first_timeout_ms;
	int idle_timeout_ms;
	int disable_timeout_ms;
	int drain_ms;
	bool verbose;
	volatile sig_atomic_t *stop_flag;
};

struct m15_release_info {
	bool disable_attempted;
	bool disable_got_resp;
	uint16_t disable_qmi_res;
	uint16_t disable_qmi_err;
	bool disable_has_sns_res;
	uint32_t disable_sns_res;
	size_t post_disable_trailing_events;
	bool del_lookup_sent;
	bool socket_closed;
	int stop_signal;
};

struct m15_accel_summary {
	enum m15_accel_rc rc;
	char source_label[32]; /* "LIVE" or "REPLAY" or "SIMULATED" */
	struct m15_endpoint endpoint;
	bool has_endpoint;
	struct m15_accel_target target;
	struct m15_phys_cfg phys_cfg;
	struct m15_release_info release;

	bool got_config_resp;
	uint16_t config_qmi_res;
	uint16_t config_qmi_err;
	uint64_t client_id;
	uint32_t config_sns_res;

	bool got_error_event;
	uint64_t error_code;
	bool del_server_seen;
	bool hit_sample_limit;
	bool idle_timed_out;

	uint64_t tick_hz;
	const char *tick_hz_source;
	float requested_rate_hz;

	size_t valid_samples;
	size_t bad_len_events;
	size_t nonfinite_events;
	size_t ignored_packets;
	size_t ignored_events;
	size_t qmi_batches;
	size_t max_batch_len;
	double avg_batch_len;
	size_t status_counts[4];

	double first_frame_ms;
	double host_span_ms;
	double dsp_span_ms;
	double observed_tick_hz;
	double clock_drift_pct;
	double effective_dsp_hz;
	double effective_host_hz;

	size_t ts_backward_count;
	size_t ts_duplicate_count;
	size_t est_missed_frames;
	double dt_min_ms;
	double dt_p50_ms;
	double dt_p95_ms;
	double dt_max_ms;

	double mean_ax, mean_ay, mean_az;
	double std_ax, std_ay, std_az;
	double norm_mean, norm_min, norm_max, norm_std;
	char unit_verdict[64];
};

struct m15_face_stats {
	const char *face_name;
	char path[256];
	bool loaded;
	bool valid;
	char fail_reason[128];
	size_t total_samples;
	size_t stable_samples;
	double stable_duration_ms;
	double mean_ax, mean_ay, mean_az;
	double std_ax, std_ay, std_az;
	double norm_mean;
	int dom_axis;     /* 0=X, 1=Y, 2=Z */
	int dom_sign;     /* +1 or -1 */
	double dom_ratio; /* |mean[dom_axis]| / norm_mean */
};

struct m15_sixface_report {
	bool pass;
	char verdict[192];
	struct m15_face_stats faces[6]; /* up, down, left, right, top, bottom */
	bool pair_up_down_ok;
	bool pair_left_right_ok;
	bool pair_top_bottom_ok;
	bool axes_orthogonal_ok;
};

/* Helpers */
const char *m15_rc_name(enum m15_accel_rc rc);
const char *m15_status_name(uint8_t status);
const char *m15_std_error_name(uint64_t code);
uint64_t m15_detect_tick_hz(const char **out_source);

/* Low-level wire builders (also used by unit tests) */
void m15_build_qrtr_ctrl(uint8_t out[M15_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			 uint32_t service, uint32_t instance, uint32_t node, uint32_t port);
int m15_build_qmi_client_req(uint16_t txn_id, const uint8_t *pb, size_t pb_len,
			     uint8_t *out, size_t cap, size_t *out_len);
int m15_encode_suid_req_pb(const char *datatype, uint8_t *out, size_t cap, size_t *out_len);
int m15_encode_attr_req_pb(const struct m15_suid *suid, uint8_t *out, size_t cap, size_t *out_len);
int m15_encode_sensor_config_pb(const struct m15_suid *suid, float rate_hz,
				uint8_t *out, size_t cap, size_t *out_len);
int m15_encode_disable_req_pb(const struct m15_suid *suid,
			      uint8_t *out, size_t cap, size_t *out_len);

/* Real AF_QIPCRTR transport */
int m15_open_qrtr_transport(struct m15_accel_transport *tr);
void m15_close_transport(struct m15_accel_transport *tr);

/*
 * Dynamic accel discovery + attribute verification (separate socket/transport session).
 * Strictly enforces: unique SUID (count == 1), NAME=="bma4xy", VENDOR=="BOSCH",
 * TYPE=="accel", AVAILABLE==true, PHYSICAL_SENSOR==true, RATES includes 25 Hz.
 */
enum m15_accel_rc m15_discover_and_verify_accel(struct m15_accel_transport *tr_suid,
						struct m15_accel_transport *tr_attr,
						int timeout_ms, bool verbose,
						struct m15_endpoint *out_ep,
						struct m15_accel_target *out_target);

/*
 * Bounded live 25 Hz capture on a verified target SUID.
 * Always executes Layer 1 (SNS_CLIENT_DISABLE_REQ + ACK + drain) and DEL_LOOKUP before return.
 * Caller allocates samples buffer of capacity opts->max_samples (<= M15_ACCEL_MAX_SAMPLES).
 */
enum m15_accel_rc m15_capture_accel_stream(struct m15_accel_transport *tr,
					   const struct m15_accel_target *target,
					   const struct m15_capture_opts *opts,
					   struct m15_accel_sample *samples,
					   size_t *out_count,
					   struct m15_accel_summary *summary);

/* Summary computation (shared by live capture & offline CSV replay) */
void m15_compute_summary(const struct m15_accel_sample *samples, size_t count,
			 int64_t capture_start_ns,
			 uint64_t tick_hz, const char *tick_hz_source,
			 float requested_rate_hz,
			 struct m15_accel_summary *summary);

/* CSV I/O */
int m15_write_csv(const char *path, const struct m15_accel_summary *summary,
		  const struct m15_accel_sample *samples, size_t count);
int m15_read_csv(const char *path, struct m15_accel_sample *samples, size_t max_samples,
		 size_t *out_count, uint64_t *out_tick_hz, char *out_source, size_t source_cap);

/* Offline 6-face orientation analysis (paths order: up, down, left, right, top, bottom) */
enum m15_accel_rc m15_analyze_sixface(const char *const face_paths[6],
				      int trim_ms, int min_stable_ms,
				      uint64_t override_tick_hz,
				      struct m15_sixface_report *report);

/* Formatted printers */
void m15_print_summary(const struct m15_accel_summary *s);
void m15_print_sixface_report(const struct m15_sixface_report *r);

#endif /* M15_ACCEL_CORE_H */
