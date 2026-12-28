/*
 * M15-T1-R3 FastRPC Reverse-RPC Listener Protocol & Dispatcher.
 *
 * Byte-verified against:
 *   - Mainline Linux #93 include/uapi/misc/fastrpc.h
 *   - qualcomm/fastrpc (BSD-3-Clause) protocol definitions
 *   - Offline device libraries: libadsprpc.so, libadsp_default_listener.so,
 *     libsns_registry_skel.so
 */
#ifndef M15_FASTRPC_PROTO_H
#define M15_FASTRPC_PROTO_H

#include "m15_vfs.h"

#include <misc/fastrpc.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define M15_STATIC_HANDLE_REMOTECTL  0U
#define M15_STATIC_HANDLE_LISTENER   3U

#define M15_HANDLE_APPS_STD          0x1001U
#define M15_HANDLE_SNS_REGISTRY      0x1002U

#define M15_MAX_RPC_ARGS             32U
#define M15_INIT_RPC_BUF_SZ          (64U * 1024U)
#define M15_MAX_RPC_BUF_SZ           (4U * 1024U * 1024U)

/* FastRPC scalar helpers */
#define M15_SC_MAKE(method, in, out) \
    ((((uint32_t)(method) & 0x1fU) << 24) | (((uint32_t)(in) & 0xffU) << 16) | (((uint32_t)(out) & 0xffU) << 8))
#define M15_SC_METHOD(sc)            (((uint32_t)(sc) >> 24) & 0x1fU)
#define M15_SC_INBUFS(sc)            (((uint32_t)(sc) >> 16) & 0xffU)
#define M15_SC_OUTBUFS(sc)           (((uint32_t)(sc) >> 8) & 0xffU)
#define M15_SC_INHANDLES(sc)         (((uint32_t)(sc) >> 4) & 0x0fU)
#define M15_SC_OUTHANDLES(sc)        ((uint32_t)(sc) & 0x0fU)

struct m15_rpc_buf {
    uint8_t *pv;
    uint32_t len;
};

struct m15_fastrpc_transport {
    void *ctx;
    int (*invoke)(void *ctx,
                  uint32_t handle,
                  uint32_t sc,
                  struct fastrpc_invoke_args *args,
                  uint32_t n_args,
                  int *out_errno);
};

struct m15_listener_metrics {
    uint64_t requests_total;
    uint64_t remotectl_calls;
    uint64_t remotectl_unknown_modules;
    uint64_t apps_std_calls;
    uint64_t sns_registry_calls;
    uint64_t unknown_handle_calls;
    uint64_t get_in_bufs_calls;
    uint64_t expired_retries;
    uint64_t bad_requests;
    uint64_t log_lines_emitted;
    uint64_t log_lines_suppressed;
    int      loop_exit_rc;
    int      loop_exit_errno;
};

struct m15_listener_ctx {
    struct m15_fastrpc_transport transport;
    struct m15_vfs *vfs;
    FILE *log_fp;
    bool verbose;
    uint64_t start_ns;
    atomic_bool *stop_flag;
    struct m15_listener_metrics metrics;
};

/* Real kernel ioctl transport adapter */
int m15_kernel_invoke(void *ctx,
                      uint32_t handle,
                      uint32_t sc,
                      struct fastrpc_invoke_args *args,
                      uint32_t n_args,
                      int *out_errno);

/* Timing helper */
uint64_t m15_now_ns(void);

/* sbuf pack/unpack helpers (exposed for unit testing) */
int m15_sbuf_unpack_in(const uint8_t *in_buf,
                       uint32_t in_len,
                       uint32_t n_in,
                       uint32_t n_out,
                       struct m15_rpc_buf *pra);
int m15_sbuf_prepare_out(uint8_t **out_buf_io,
                         uint32_t *out_cap_io,
                         uint32_t n_in,
                         uint32_t n_out,
                         struct m15_rpc_buf *pra,
                         uint32_t *out_len_out);

/* Forward RPC calls initiated by AP to sensors_pd */
int m15_adsp_listener_init2(struct m15_listener_ctx *lctx, int *out_errno);
int m15_remotectl_open(struct m15_listener_ctx *lctx,
                       const char *name,
                       uint32_t *handle_out,
                       int32_t *dlerr_out,
                       char *dlerrstr,
                       size_t dlerrstr_sz,
                       int *out_errno);
int m15_remotectl_close(struct m15_listener_ctx *lctx,
                        uint32_t handle,
                        int32_t *dlerr_out,
                        int *out_errno);
int m15_adsp_default_listener_register(struct m15_listener_ctx *lctx,
                                       uint32_t default_listener_handle,
                                       int *out_errno);

/* Reverse RPC single-request dispatcher (exposed for direct unit tests) */
int m15_dispatch_reverse_rpc(struct m15_listener_ctx *lctx,
                             uint32_t handle,
                             uint32_t sc,
                             struct m15_rpc_buf *pra);

/* Blocking listener worker loop (adsp_listener_next2 + get_in_bufs2) */
int m15_listener_loop(struct m15_listener_ctx *lctx);

#endif /* M15_FASTRPC_PROTO_H */
