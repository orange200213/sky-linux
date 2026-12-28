/*
 * m15_orient_ssc.h - Live 25 Hz BMA4xy SSC streaming driver for M15-T3 orientation
 *
 * Reuses M15-T2 byte-verified QRTR/QMI/Protobuf protocol:
 *   - Dynamic accel SUID discovery (requires unique count == 1)
 *   - Attribute gate (bma4xy, BOSCH, accel, AVAILABLE=true, PHYSICAL_SENSOR=true, 25 Hz)
 *   - Single-stream 25 Hz subscription with bounded duration/samples/timeouts
 *   - O(1) streaming feed into shared m15_orient_sm + optional line-by-line CSV log
 *   - Scriptable live lock/unlock via SIGUSR1/SIGUSR2 and optional --lock-file
 *   - Two-layer verified release: SNS_CLIENT_DISABLE_REQ (10) + drain + DEL_LOOKUP + close()
 */
#ifndef M15_ORIENT_SSC_H
#define M15_ORIENT_SSC_H

#include "m15_orient_sm.h"

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define M15O_QRTR_PORT_CTRL 0xfffffffeu
#define M15O_QRTR_CTRL_PKT_SIZE 20u

enum m15o_qrtr_cmd {
	M15O_QRTR_CMD_NEW_SERVER = 4,
	M15O_QRTR_CMD_DEL_SERVER = 5,
	M15O_QRTR_CMD_NEW_LOOKUP = 10,
	M15O_QRTR_CMD_DEL_LOOKUP = 11,
};

struct m15o_qrtr_sockaddr {
	unsigned short sq_family;
	uint32_t sq_node;
	uint32_t sq_port;
};

#define M15O_QMI_HDR_SIZE 7u
#define M15O_QMI_TYPE_REQUEST 0x00u
#define M15O_QMI_TYPE_RESPONSE 0x02u
#define M15O_QMI_TYPE_INDICATION 0x04u

#define M15O_SNS_CLIENT_SVC_ID 400u
#define M15O_SNS_CLIENT_SVC_VER 1u
#define M15O_SNS_CLIENT_REQ_V01 0x0020u
#define M15O_SNS_CLIENT_RESP_V01 0x0020u
#define M15O_SNS_CLIENT_REPORT_IND_V01 0x0021u
#define M15O_SNS_CLIENT_JUMBO_REPORT_IND_V01 0x0022u

#define M15O_SNS_MAX_PAYLOAD_V01 1000u
#define M15O_SNS_MAX_JUMBO_PAYLOAD_V01 62000u
#define M15O_RECV_BUF_SIZE 65536u

#define M15O_SUID_LOOKUP_LOW 0xababababababababULL
#define M15O_SUID_LOOKUP_HIGH 0xababababababababULL
#define M15O_SNS_STD_MSGID_ATTR_REQ 1u
#define M15O_SNS_CLIENT_MSGID_DISABLE_REQ 10u
#define M15O_SNS_STD_MSGID_ATTR_EVENT 128u
#define M15O_SNS_STD_MSGID_ERROR_EVENT 130u
#define M15O_SNS_SUID_MSGID_REQ 512u
#define M15O_SNS_STD_SENSOR_MSGID_CONFIG 513u
#define M15O_SNS_SUID_MSGID_EVENT 768u
#define M15O_SNS_STD_SENSOR_MSGID_PHYS_CFG_EVENT 768u
#define M15O_SNS_STD_SENSOR_MSGID_EVENT 1025u

#define M15O_ALLOWED_RATE_HZ 25.0f
#define M15O_MIN_DURATION_MS 1000
#define M15O_MAX_DURATION_MS 300000
#define M15O_MIN_SAMPLES 10u
#define M15O_MAX_SAMPLES 20000u
#define M15O_MIN_TIMEOUT_MS 100
#define M15O_MAX_TIMEOUT_MS 10000
#define M15O_MAX_DRAIN_MS 2000

enum m15o_rc {
	M15O_RC_OK = 0,
	M15O_RC_USAGE = 1,
	M15O_RC_NO_SERVICE = 2,
	M15O_RC_TRANSPORT = 3,
	M15O_RC_TIMEOUT = 4,
	M15O_RC_REMOTE_REJECT = 5,
	M15O_RC_PARSE_ERROR = 6,
	M15O_RC_EMPTY_LIST = 7,
	M15O_RC_TARGET_MISMATCH = 8,
	M15O_RC_INTERRUPTED = 9,
};

struct m15o_suid {
	uint64_t low;
	uint64_t high;
};

struct m15o_endpoint {
	uint32_t service;
	uint32_t raw_instance;
	uint32_t node;
	uint32_t port;
};

struct m15o_transport {
	void *ctx;
	uint32_t local_node;
	uint32_t local_port;
	uint64_t tick_hz;
	const char *tick_hz_source;
	int (*send_pkt)(void *ctx, const struct m15o_qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len);
	ssize_t (*recv_pkt)(void *ctx, struct m15o_qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms);
	int64_t (*now_ns)(void *ctx);
	void (*close_fn)(void *ctx);
};

struct m15o_target {
	struct m15o_suid suid;
	char name[64];
	char vendor[64];
	char type[64];
	bool has_available;
	bool available;
	bool has_physical_sensor;
	bool physical_sensor;
	bool supports_25hz;
	char mismatch_reason[160];
};

struct m15o_live_opts {
	int duration_ms;
	size_t max_samples;
	int lookup_timeout_ms;
	int first_timeout_ms;
	int idle_timeout_ms;
	int disable_timeout_ms;
	int drain_ms;
	const char *lock_file; /* Optional file polled for '1'/'0' */
	const char *csv_path;  /* Optional streaming CSV log */
	bool verbose;
	volatile sig_atomic_t *stop_flag;
	volatile sig_atomic_t *lock_sig_flag; /* 1=lock(SIGUSR1), 2=unlock(SIGUSR2), 0=none */
};

struct m15o_release_info {
	bool disable_attempted;
	bool disable_got_resp;
	uint16_t disable_qmi_res;
	uint32_t disable_sns_res;
	size_t post_disable_trailing;
	bool del_lookup_sent;
	bool socket_closed;
	int stop_signal;
};

struct m15o_live_summary {
	enum m15o_rc rc;
	struct m15o_endpoint endpoint;
	bool has_endpoint;
	struct m15o_target target;
	bool got_config_resp;
	uint64_t client_id;
	bool phys_cfg_seen;
	float phys_sample_rate;
	char phys_op_mode[64];
	bool phys_dri;
	bool got_error_event;
	uint64_t error_code;
	bool del_server_seen;
	bool hit_sample_limit;
	bool idle_timed_out;
	size_t bad_len_events;
	size_t ignored_packets;
	size_t ignored_events;
	size_t qmi_batches;
	double first_frame_ms;
	double total_elapsed_ms;
	uint64_t tick_hz;
	const char *tick_hz_source;
	enum m15_orient final_orient;
	bool final_locked;
	struct m15_orient_stats orient_stats;
	struct m15o_release_info release;
};

const char *m15o_rc_name(enum m15o_rc rc);
uint64_t m15o_detect_tick_hz(const char **out_source);
void m15o_build_qrtr_ctrl(uint8_t out[M15O_QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			  uint32_t service, uint32_t instance, uint32_t node, uint32_t port);

int m15o_open_qrtr_transport(struct m15o_transport *tr);
void m15o_close_transport(struct m15o_transport *tr);

enum m15o_rc m15o_discover_and_verify_accel(struct m15o_transport *tr_suid,
					    struct m15o_transport *tr_attr,
					    int timeout_ms,
					    struct m15o_endpoint *out_ep,
					    struct m15o_target *out_target);

enum m15o_rc m15o_run_live_orientation(struct m15o_transport *tr,
				       const struct m15o_target *target,
				       const struct m15_orient_cfg *orient_cfg,
				       const struct m15o_live_opts *opts,
				       m15_orient_change_cb on_change,
				       m15_orient_lock_cb on_lock, void *cb_ctx,
				       struct m15o_live_summary *summary);

#endif /* M15_ORIENT_SSC_H */
