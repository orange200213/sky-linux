/*
 * m15_ssc_discovery.c - Bounded read-only SSC SUID & Attribute diagnostic CLI
 *
 * Strictly read-only:
 *   - Sends only SNS_SUID_REQ (512) and one-shot SNS_STD_ATTR_REQ (1, register_updates=0)
 *   - Never subscribes to sensor data streams or modifies Registry files
 *   - Bounded timeouts/observation windows, DEL_LOOKUP + close on exit
 */
#define _POSIX_C_SOURCE 200809L

#include "m15_ssc_proto.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const k_r5_matrix_datatypes[] = {
	"timer",
	"registry",
	"async_com_port",
	"ambient_light",
	"ambient_light_cal_strm",
	"accel",
	"motion_detect",
	"sensor_temperature",
	"mag",
	"sar",
	"sar_sensor",
	"interrupt",
	"accel_cal",
	"mag_cal",
	"device_orient",
	"resampler",
	"remote_proc_state",
	"device_mode",
};

static void print_usage(const char *argv0)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s --list [--timeout-ms N]\n"
		"  %s --lookup <datatype> [--default-only] [--register-updates] [--wait-ms N]\n"
		"                        [--timeout-ms N] [--attrs] [--verbose]\n"
		"  %s --attrs-suid <high_hex>:<low_hex> [--timeout-ms N] [--verbose]\n"
		"  %s --matrix [--default-only] [--register-updates] [--wait-ms N]\n"
		"              [--timeout-ms N] [--attrs] [--verbose]\n"
		"\n"
		"Bounds:\n"
		"  --timeout-ms : 100..%d (default 3000)\n"
		"  --wait-ms    : 0..%d (default 0; with --register-updates default 5000)\n"
		"\n"
		"Exit codes (aligned with m15-ssc-probe):\n"
		"  0=OK 1=USAGE 2=NO_SERVICE 3=TRANSPORT 4=TIMEOUT 5=REMOTE_REJECT 6=PARSE_ERROR 7=EMPTY_LIST\n",
		argv0, argv0, argv0, argv0, SSC_MAX_TIMEOUT_MS, SSC_MAX_WAIT_MS);
}

static bool parse_int_range(const char *s, int lo, int hi, int *out)
{
	char *end = NULL;
	long v;

	if (!s || !*s)
		return false;
	errno = 0;
	v = strtol(s, &end, 10);
	if (errno != 0 || !end || *end != '\0')
		return false;
	if (v < lo || v > hi)
		return false;
	*out = (int)v;
	return true;
}

static bool parse_suid_hex(const char *s, struct ssc_suid *out)
{
	const char *colon;
	char hi_buf[32], lo_buf[32];
	char *end = NULL;
	unsigned long long hi, lo;
	size_t hi_len, lo_len;

	if (!s || !out)
		return false;
	colon = strchr(s, ':');
	if (!colon)
		return false;
	hi_len = (size_t)(colon - s);
	lo_len = strlen(colon + 1);
	if (hi_len == 0 || hi_len >= sizeof(hi_buf) || lo_len == 0 || lo_len >= sizeof(lo_buf))
		return false;
	memcpy(hi_buf, s, hi_len);
	hi_buf[hi_len] = '\0';
	memcpy(lo_buf, colon + 1, lo_len + 1);

	errno = 0;
	hi = strtoull(hi_buf, &end, 16);
	if (errno != 0 || !end || *end != '\0')
		return false;
	errno = 0;
	lo = strtoull(lo_buf, &end, 16);
	if (errno != 0 || !end || *end != '\0')
		return false;

	out->high = (uint64_t)hi;
	out->low = (uint64_t)lo;
	return true;
}

static void print_attr_result(const struct ssc_attr_result *ar)
{
	size_t i;

	printf("ATTR_RESULT suid=0x%016" PRIx64 ":0x%016" PRIx64
	       " rc=%d(%s) attrs=%zu elapsed_ms=%" PRId64 " dsp_ts=%" PRIu64,
	       ar->target_suid.high, ar->target_suid.low,
	       (int)ar->rc, ssc_exit_code_name(ar->rc),
	       ar->attr_count, ar->total_elapsed_ms, ar->dsp_timestamp);
	if (ar->got_qmi_resp) {
		printf(" qmi_res=%u qmi_err=%u client_id=0x%016" PRIx64 " sns_res=%u",
		       ar->qmi_result, ar->qmi_error, ar->client_id, ar->sns_result);
	}
	if (ar->got_error_event) {
		printf(" error_event=%" PRIu64 "(%s)",
		       ar->error_code, ssc_std_error_name(ar->error_code));
	}
	printf("\n");

	for (i = 0; i < ar->attr_count; i++) {
		char val_buf[512];

		ssc_format_attr_entry(&ar->attrs[i], val_buf, sizeof(val_buf));
		printf("  ATTR id=%d(%s) val=%s\n",
		       ar->attrs[i].attr_id,
		       ssc_attr_id_name(ar->attrs[i].attr_id),
		       val_buf);
	}
	if (ar->truncated_attrs > 0)
		printf("  ATTR_TRUNCATED extra=%zu\n", ar->truncated_attrs);
}

static enum ssc_disc_exit_code run_attrs_for_suid(const struct ssc_suid *suid,
						  int timeout_ms, bool verbose)
{
	struct ssc_disc_transport tr;
	struct ssc_attr_result ar;
	int err;

	err = ssc_disc_open_qrtr(&tr, NULL);
	if (err < 0) {
		fprintf(stderr, "ERROR open AF_QIPCRTR failed: %s\n", strerror(-err));
		return SSC_DISC_EXIT_TRANSPORT;
	}
	ssc_disc_query_attrs(&tr, suid, timeout_ms, verbose, &ar);
	ssc_disc_close_transport(&tr);
	print_attr_result(&ar);
	return ar.rc;
}

static enum ssc_disc_exit_code run_one_lookup(const struct ssc_lookup_opts *opts,
					      bool fetch_attrs)
{
	struct ssc_disc_transport tr;
	struct ssc_lookup_result res;
	size_t i, j;
	int err;

	err = ssc_disc_open_qrtr(&tr, NULL);
	if (err < 0) {
		fprintf(stderr, "ERROR open AF_QIPCRTR failed: %s\n", strerror(-err));
		return SSC_DISC_EXIT_TRANSPORT;
	}

	ssc_disc_lookup_suid(&tr, opts, &res);
	ssc_disc_close_transport(&tr);

	printf("LOOKUP datatype=%s default_only=%d register_updates=%d wait_ms=%d timeout_ms=%d"
	       " rc=%d(%s) events=%zu elapsed_ms=%" PRId64,
	       opts->datatype,
	       opts->default_only ? 1 : 0,
	       opts->register_updates ? 1 : 0,
	       opts->register_updates ? opts->wait_ms : 0,
	       opts->timeout_ms,
	       (int)res.rc, ssc_exit_code_name(res.rc),
	       res.event_count, res.total_elapsed_ms);
	if (res.has_endpoint)
		printf(" node=%u port=%u", res.endpoint.node, res.endpoint.port);
	if (res.got_qmi_resp) {
		printf(" qmi_res=%u qmi_err=%u client_id=0x%016" PRIx64 " sns_res=%u",
		       res.qmi_result, res.qmi_error, res.client_id, res.sns_result);
	}
	if (res.got_error_event) {
		printf(" error_event=%" PRIu64 "(%s)",
		       res.error_code, ssc_std_error_name(res.error_code));
	}
	if (res.del_server_seen)
		printf(" del_server=1");
	if (res.ignored_packets > 0)
		printf(" ignored=%zu", res.ignored_packets);
	printf("\n");

	for (i = 0; i < res.event_count; i++) {
		const struct ssc_suid_event_record *ev = &res.events[i];

		printf("  EVENT seq=%u elapsed_ms=%" PRId64 " dsp_ts=%" PRIu64 " datatype=%s count=%zu\n",
		       ev->seq, ev->elapsed_ms, ev->dsp_timestamp,
		       opts->datatype, ev->suid_count);
		for (j = 0; j < ev->suid_count; j++) {
			printf("    SUID[%zu] high=0x%016" PRIx64 " low=0x%016" PRIx64 "\n",
			       j, ev->suids[j].high, ev->suids[j].low);
		}
	}

	if (fetch_attrs && res.event_count > 0) {
		const struct ssc_suid_event_record *last = &res.events[res.event_count - 1u];

		for (j = 0; j < last->suid_count; j++)
			(void)run_attrs_for_suid(&last->suids[j], opts->timeout_ms, opts->verbose);
	}

	return res.rc;
}

int main(int argc, char **argv)
{
	enum { MODE_NONE = 0, MODE_LIST, MODE_LOOKUP, MODE_ATTRS_SUID, MODE_MATRIX } mode = MODE_NONE;
	const char *datatype = NULL;
	const char *suid_arg = NULL;
	bool default_only = false;
	bool register_updates = false;
	bool wait_ms_set = false;
	bool fetch_attrs = false;
	bool verbose = false;
	int timeout_ms = 3000;
	int wait_ms = 0;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			print_usage(argv[0]);
			return SSC_DISC_EXIT_OK;
		} else if (strcmp(argv[i], "--list") == 0) {
			if (mode != MODE_NONE) {
				print_usage(argv[0]);
				return SSC_DISC_EXIT_USAGE;
			}
			mode = MODE_LIST;
		} else if (strcmp(argv[i], "--lookup") == 0 && i + 1 < argc) {
			if (mode != MODE_NONE) {
				print_usage(argv[0]);
				return SSC_DISC_EXIT_USAGE;
			}
			mode = MODE_LOOKUP;
			datatype = argv[++i];
		} else if (strcmp(argv[i], "--attrs-suid") == 0 && i + 1 < argc) {
			if (mode != MODE_NONE) {
				print_usage(argv[0]);
				return SSC_DISC_EXIT_USAGE;
			}
			mode = MODE_ATTRS_SUID;
			suid_arg = argv[++i];
		} else if (strcmp(argv[i], "--matrix") == 0) {
			if (mode != MODE_NONE) {
				print_usage(argv[0]);
				return SSC_DISC_EXIT_USAGE;
			}
			mode = MODE_MATRIX;
		} else if (strcmp(argv[i], "--default-only") == 0) {
			default_only = true;
		} else if (strcmp(argv[i], "--register-updates") == 0) {
			register_updates = true;
		} else if (strcmp(argv[i], "--attrs") == 0) {
			fetch_attrs = true;
		} else if (strcmp(argv[i], "--verbose") == 0) {
			verbose = true;
		} else if (strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 100, SSC_MAX_TIMEOUT_MS, &timeout_ms)) {
				fprintf(stderr, "ERROR invalid --timeout-ms (allowed 100..%d)\n",
					SSC_MAX_TIMEOUT_MS);
				return SSC_DISC_EXIT_USAGE;
			}
		} else if (strcmp(argv[i], "--wait-ms") == 0 && i + 1 < argc) {
			if (!parse_int_range(argv[++i], 0, SSC_MAX_WAIT_MS, &wait_ms)) {
				fprintf(stderr, "ERROR invalid --wait-ms (allowed 0..%d)\n",
					SSC_MAX_WAIT_MS);
				return SSC_DISC_EXIT_USAGE;
			}
			wait_ms_set = true;
		} else {
			fprintf(stderr, "ERROR unknown or incomplete option: %s\n", argv[i]);
			print_usage(argv[0]);
			return SSC_DISC_EXIT_USAGE;
		}
	}

	if (mode == MODE_NONE) {
		print_usage(argv[0]);
		return SSC_DISC_EXIT_USAGE;
	}

	if (register_updates && !wait_ms_set)
		wait_ms = 5000;

	if (mode == MODE_LIST) {
		struct ssc_disc_transport tr;
		struct ssc_service_entry entries[SSC_MAX_SERVICES];
		size_t count = 0, idx;
		enum ssc_disc_exit_code rc;
		int err = ssc_disc_open_qrtr(&tr, NULL);

		if (err < 0) {
			fprintf(stderr, "ERROR open AF_QIPCRTR failed: %s\n", strerror(-err));
			return SSC_DISC_EXIT_TRANSPORT;
		}
		rc = ssc_disc_list_services(&tr, timeout_ms, entries, SSC_MAX_SERVICES, &count);
		ssc_disc_close_transport(&tr);

		printf("QRTR_SERVICES count=%zu rc=%d(%s)\n", count, (int)rc, ssc_exit_code_name(rc));
		for (idx = 0; idx < count && idx < SSC_MAX_SERVICES; idx++) {
			printf("  SERVICE id=0x%x(%u) ver=%u inst=%u raw_inst=0x%08x node=%u port=%u\n",
			       entries[idx].service, entries[idx].service,
			       entries[idx].version, entries[idx].instance,
			       entries[idx].raw_instance,
			       entries[idx].node, entries[idx].port);
		}
		return (int)rc;
	}

	if (mode == MODE_ATTRS_SUID) {
		struct ssc_suid suid;

		if (!parse_suid_hex(suid_arg, &suid)) {
			fprintf(stderr, "ERROR invalid --attrs-suid format (expected <high_hex>:<low_hex>)\n");
			return SSC_DISC_EXIT_USAGE;
		}
		return (int)run_attrs_for_suid(&suid, timeout_ms, verbose);
	}

	if (mode == MODE_LOOKUP) {
		struct ssc_lookup_opts opts = {
			.datatype = datatype,
			.default_only = default_only,
			.register_updates = register_updates,
			.timeout_ms = timeout_ms,
			.wait_ms = wait_ms,
			.verbose = verbose,
		};
		return (int)run_one_lookup(&opts, fetch_attrs);
	}

	/* MODE_MATRIX */
	{
		size_t idx;
		size_t n_total = sizeof(k_r5_matrix_datatypes) / sizeof(k_r5_matrix_datatypes[0]);
		size_t n_nonempty = 0, n_empty = 0, n_other = 0;

		printf("MATRIX_START count=%zu default_only=%d register_updates=%d wait_ms=%d timeout_ms=%d attrs=%d\n",
		       n_total, default_only ? 1 : 0, register_updates ? 1 : 0,
		       register_updates ? wait_ms : 0, timeout_ms, fetch_attrs ? 1 : 0);
		for (idx = 0; idx < n_total; idx++) {
			struct ssc_lookup_opts opts = {
				.datatype = k_r5_matrix_datatypes[idx],
				.default_only = default_only,
				.register_updates = register_updates,
				.timeout_ms = timeout_ms,
				.wait_ms = wait_ms,
				.verbose = verbose,
			};
			enum ssc_disc_exit_code rc = run_one_lookup(&opts, fetch_attrs);

			if (rc == SSC_DISC_EXIT_OK)
				n_nonempty++;
			else if (rc == SSC_DISC_EXIT_EMPTY_LIST)
				n_empty++;
			else
				n_other++;
		}
		printf("MATRIX_SUMMARY total=%zu nonempty=%zu empty=%zu errors=%zu\n",
		       n_total, n_nonempty, n_empty, n_other);
		return (n_other > 0) ? SSC_DISC_EXIT_TRANSPORT
				     : ((n_nonempty > 0) ? SSC_DISC_EXIT_OK : SSC_DISC_EXIT_EMPTY_LIST);
	}
}
