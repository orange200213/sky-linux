/*
 * m15_ssc_proto.h - Bounded read-only QRTR/QMI/SSC SUID & Attribute protocol
 *
 * Read-only diagnostic library for SM4450 sky M15-T1-R5:
 *   - Reuses T1 verified QRTR/QMI/Protobuf wire protocol (SNS_CLIENT_SVC 0x190 v1)
 *   - Supports configurable SUID discovery (default_only, bounded register_updates)
 *   - Supports byte-verified one-shot SNS_STD_ATTR_REQ (1) / SNS_STD_ATTR_EVENT (128)
 *     verified against device libsnsapi.so & libsns_api.so (incl. sfixed64 sint 0x21
 *     and JUMBO_REPORT_IND 0x0022)
 *   - Never subscribes to sensor data streams or mutates Registry state.
 */
#ifndef M15_SSC_PROTO_H
#define M15_SSC_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define QRTR_PORT_CTRL 0xfffffffeu
#define QRTR_CTRL_PKT_SIZE 20u

enum ssc_qrtr_cmd {
	SSC_QRTR_CMD_DATA = 1,
	SSC_QRTR_CMD_HELLO = 2,
	SSC_QRTR_CMD_BYE = 3,
	SSC_QRTR_CMD_NEW_SERVER = 4,
	SSC_QRTR_CMD_DEL_SERVER = 5,
	SSC_QRTR_CMD_DEL_CLIENT = 6,
	SSC_QRTR_CMD_RESUME_TX = 7,
	SSC_QRTR_CMD_EXIT = 8,
	SSC_QRTR_CMD_PING = 9,
	SSC_QRTR_CMD_NEW_LOOKUP = 10,
	SSC_QRTR_CMD_DEL_LOOKUP = 11,
};

struct ssc_qrtr_sockaddr {
	unsigned short sq_family;
	uint32_t sq_node;
	uint32_t sq_port;
};

/* QMI wire definitions (Linux include/linux/soc/qcom/qmi.h) */
#define SSC_QMI_HDR_SIZE 7u
#define SSC_QMI_TYPE_REQUEST 0x00u
#define SSC_QMI_TYPE_RESPONSE 0x02u
#define SSC_QMI_TYPE_INDICATION 0x04u

/* SNS_CLIENT_SVC (service 400 / 0x190, IDL v1.3) */
#define SSC_SNS_CLIENT_SVC_ID 400u
#define SSC_SNS_CLIENT_SVC_VER 1u
#define SSC_SNS_CLIENT_REQ_V01 0x0020u
#define SSC_SNS_CLIENT_RESP_V01 0x0020u
#define SSC_SNS_CLIENT_REPORT_IND_V01 0x0021u
#define SSC_SNS_CLIENT_JUMBO_REPORT_IND_V01 0x0022u

#define SSC_SNS_CLIENT_MAX_PAYLOAD_V01 1000u
#define SSC_SNS_CLIENT_MAX_JUMBO_PAYLOAD_V01 62000u
#define SSC_RECV_BUF_SIZE 65536u

/* SSC protobuf message IDs (verified from libsnsapi.so & libsns_api.so) */
#define SSC_SUID_LOOKUP_SUID_LOW 0xababababababababULL
#define SSC_SUID_LOOKUP_SUID_HIGH 0xababababababababULL
#define SSC_STD_MSGID_ATTR_REQ 1u
#define SSC_STD_MSGID_ATTR_EVENT 128u
#define SSC_STD_MSGID_ERROR_EVENT 130u
#define SSC_SUID_MSGID_REQ 512u
#define SSC_SUID_MSGID_EVENT 768u

#define SSC_STD_CLIENT_PROCESSOR_APSS 1u
#define SSC_CLIENT_DELIVERY_WAKEUP 0u

/* Bounded limits */
#define SSC_MAX_TIMEOUT_MS 30000
#define SSC_MAX_WAIT_MS 30000
#define SSC_MAX_SERVICES 256u
#define SSC_MAX_SUIDS_PER_EVENT 64u
#define SSC_MAX_EVENT_RECORDS 64u
#define SSC_MAX_ATTRS 48u
#define SSC_MAX_ATTR_ITEMS 32u
#define SSC_MAX_ATTR_STR 160u
#define SSC_MAX_ATTR_SUB_ITEMS 8u

/* Exit codes aligned with tools/m15-ssc-probe.c */
enum ssc_disc_exit_code {
	SSC_DISC_EXIT_OK = 0,
	SSC_DISC_EXIT_USAGE = 1,
	SSC_DISC_EXIT_NO_SERVICE = 2,
	SSC_DISC_EXIT_TRANSPORT = 3,
	SSC_DISC_EXIT_TIMEOUT = 4,
	SSC_DISC_EXIT_REMOTE_REJECT = 5,
	SSC_DISC_EXIT_PARSE_ERROR = 6,
	SSC_DISC_EXIT_EMPTY_LIST = 7,
};

struct ssc_service_entry {
	uint32_t service;
	uint32_t raw_instance;
	uint32_t version;
	uint32_t instance;
	uint32_t node;
	uint32_t port;
};

struct ssc_suid {
	uint64_t low;
	uint64_t high;
};

struct ssc_disc_transport {
	void *ctx;
	uint32_t local_node;
	uint32_t local_port;
	int (*send_pkt)(void *ctx, const struct ssc_qrtr_sockaddr *dst,
			const uint8_t *buf, size_t len);
	ssize_t (*recv_pkt)(void *ctx, struct ssc_qrtr_sockaddr *src,
			    uint8_t *buf, size_t cap, int timeout_ms);
	int64_t (*now_ms)(void *ctx);
	void (*close_fn)(void *ctx);
};

struct ssc_suid_event_record {
	uint32_t seq;
	int64_t elapsed_ms;
	uint64_t dsp_timestamp;
	size_t suid_count;
	struct ssc_suid suids[SSC_MAX_SUIDS_PER_EVENT];
};

struct ssc_lookup_opts {
	const char *datatype;
	bool default_only;
	bool register_updates;
	int timeout_ms;
	int wait_ms;
	bool verbose;
};

struct ssc_lookup_result {
	enum ssc_disc_exit_code rc;
	struct ssc_service_entry endpoint;
	bool has_endpoint;
	bool got_qmi_resp;
	uint16_t qmi_result;
	uint16_t qmi_error;
	bool has_client_id;
	uint64_t client_id;
	bool has_sns_result;
	uint32_t sns_result;
	bool got_error_event;
	uint64_t error_code;
	bool del_server_seen;
	size_t ignored_packets;
	size_t event_count;
	size_t dropped_events;
	struct ssc_suid_event_record events[SSC_MAX_EVENT_RECORDS];
	int64_t total_elapsed_ms;
};

enum ssc_attr_val_kind {
	SSC_ATTR_VAL_NONE = 0,
	SSC_ATTR_VAL_STR,
	SSC_ATTR_VAL_FLT,
	SSC_ATTR_VAL_SINT,
	SSC_ATTR_VAL_BOOL,
	SSC_ATTR_VAL_SUBTYPE,
};

struct ssc_attr_leaf {
	enum ssc_attr_val_kind kind;
	char str[SSC_MAX_ATTR_STR];
	float flt;
	int64_t sint;
	bool boolean;
};

struct ssc_attr_item {
	enum ssc_attr_val_kind kind;
	char str[SSC_MAX_ATTR_STR];
	float flt;
	int64_t sint;
	bool boolean;
	size_t sub_count;
	struct ssc_attr_leaf sub_items[SSC_MAX_ATTR_SUB_ITEMS];
};

struct ssc_attr_entry {
	int32_t attr_id;
	size_t item_count;
	size_t truncated_items;
	struct ssc_attr_item items[SSC_MAX_ATTR_ITEMS];
};

struct ssc_attr_result {
	enum ssc_disc_exit_code rc;
	struct ssc_service_entry endpoint;
	bool has_endpoint;
	struct ssc_suid target_suid;
	bool got_qmi_resp;
	uint16_t qmi_result;
	uint16_t qmi_error;
	bool has_client_id;
	uint64_t client_id;
	bool has_sns_result;
	uint32_t sns_result;
	bool got_error_event;
	uint64_t error_code;
	bool del_server_seen;
	uint64_t dsp_timestamp;
	size_t ignored_packets;
	size_t attr_count;
	size_t truncated_attrs;
	struct ssc_attr_entry attrs[SSC_MAX_ATTRS];
	int64_t total_elapsed_ms;
};

/* Human-readable enum helpers */
const char *ssc_std_error_name(uint64_t code);
const char *ssc_attr_id_name(int32_t attr_id);
const char *ssc_stream_type_name(int64_t v);
const char *ssc_rigid_body_name(int64_t v);
const char *ssc_exit_code_name(enum ssc_disc_exit_code rc);

/* Low-level wire helpers (also used by unit tests) */
int ssc_encode_suid_req_pb(const char *datatype, bool register_updates, bool default_only,
			   uint8_t *out, size_t cap, size_t *out_len);
int ssc_encode_attr_req_pb(const struct ssc_suid *target_suid,
			   uint8_t *out, size_t cap, size_t *out_len);
int ssc_build_qmi_client_req(uint16_t txn_id, const uint8_t *pb, size_t pb_len,
			     uint8_t *out, size_t cap, size_t *out_len);
void ssc_build_qrtr_ctrl(uint8_t out[QRTR_CTRL_PKT_SIZE], uint32_t cmd,
			 uint32_t service, uint32_t instance, uint32_t node, uint32_t port);

/* Real Linux AF_QIPCRTR transport */
int ssc_disc_open_qrtr(struct ssc_disc_transport *tr, int *out_fd);
void ssc_disc_close_transport(struct ssc_disc_transport *tr);

/* High-level bounded read-only operations */
enum ssc_disc_exit_code ssc_disc_list_services(struct ssc_disc_transport *tr,
					       int timeout_ms,
					       struct ssc_service_entry *out_entries,
					       size_t max_entries,
					       size_t *out_count);

enum ssc_disc_exit_code ssc_disc_lookup_suid(struct ssc_disc_transport *tr,
					     const struct ssc_lookup_opts *opts,
					     struct ssc_lookup_result *res);

enum ssc_disc_exit_code ssc_disc_query_attrs(struct ssc_disc_transport *tr,
					     const struct ssc_suid *target_suid,
					     int timeout_ms,
					     bool verbose,
					     struct ssc_attr_result *res);

/* Formatting helper for a single attribute */
void ssc_format_attr_entry(const struct ssc_attr_entry *attr, char *buf, size_t cap);

#endif /* M15_SSC_PROTO_H */
