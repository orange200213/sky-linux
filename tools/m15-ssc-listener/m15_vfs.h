/*
 * M15-T1-R4 Strictly Sandboxed Virtual Filesystem for SSC FastRPC apps_std.
 *
 * Enforces an explicit path allowlist, lexical path normalization,
 * openat(..., O_NOFOLLOW) symlink rejection, read-only real sensor configs,
 * 7 in-memory read-only hardware identity files from R1 real measurements,
 * and private volatile RW confinement under /tmp/ or /run/.
 *
 * R4 narrow expansion: allows exact /mnt/vendor/persist/sensors/registry/temp.json
 * (including normalized .../registry/../temp.json) mapped strictly to
 * <volatile_dir>/temp.json, with one-way atomic rename to registry/<group>.
 */
#ifndef M15_VFS_H
#define M15_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define M15_VFS_PATH_MAX            512
#define M15_VFS_MAX_OPEN_FILES      64
#define M15_VFS_MAX_OPEN_DIRS       16
#define M15_VFS_MAX_FILE_WRITE      (256U * 1024U)
#define M15_VFS_MAX_TOTAL_WRITE     (8U * 1024U * 1024U)
#define M15_VFS_MAX_CREATED_FILES   1024U

/* Qualcomm AEE error codes matching libadsprpc.so */
#define M15_AEE_SUCCESS             0
#define M15_AEE_EFAILED             1
#define M15_AEE_ENOMEMORY           2
#define M15_AEE_ECLASSNOTSUPPORT    3
#define M15_AEE_EBADPARM            0x0e
#define M15_AEE_EUNSUPPORTED        0x14
#define M15_AEE_ENOSUCH             0x27
#define M15_AEE_EEXPIRED            0x2e
#define M15_AEE_EBADF               9
#define M15_AEE_EACCES              13
#define M15_AEE_EINVAL              22
#define M15_AEE_ENOSPC              28

/* Exact 96-byte apps_std_STAT wire struct (libadsprpc.so 0x4a7bc..0x4a894) */
struct m15_apps_std_stat {
    uint64_t tsz;
    uint64_t dev;
    uint64_t ino;
    uint32_t mode;
    uint32_t nlink;
    uint64_t rdev;
    uint64_t size;
    int64_t  atime;
    int64_t  atimensec;
    int64_t  mtime;
    int64_t  mtimensec;
    int64_t  ctime;
    int64_t  ctimensec;
};

/* Exact 264-byte apps_std_DIRENT + bEOF wire struct (libadsprpc.so 0x49be4..0x49bf8) */
struct m15_apps_std_dirent_wire {
    int32_t  ino;
    char     name[256];
    int32_t  beof;
};

enum m15_vfs_path_kind {
    M15_VFS_DENY = 0,
    M15_VFS_VIRT_RO_FILE,
    M15_VFS_RO_FILE,
    M15_VFS_RO_DIR,
    M15_VFS_RW_VERSION_FILE,
    M15_VFS_RW_TEMP_FILE,
    M15_VFS_RW_GROUP_FILE,
    M15_VFS_RW_DIR
};

/* Distinguishes normal startup ENOENT on allowlisted paths vs sandbox policy denials */
enum m15_vfs_err_class {
    M15_ERR_NONE = 0,
    M15_ERR_ALLOWLIST_ENOENT,
    M15_ERR_SANDBOX_DENY,
    M15_ERR_OS_ERR
};

struct m15_vfs_stats {
    uint64_t ops_total;
    uint64_t opens_ok;
    uint64_t opens_ro_cfg;
    uint64_t opens_virt_id;
    uint64_t opens_rw;
    uint64_t opens_rw_version;
    uint64_t opens_rw_temp;
    uint64_t opens_rw_group;
    uint64_t opens_denied;
    uint64_t reads;
    uint64_t writes;
    uint64_t bytes_read;
    uint64_t bytes_written;
    uint64_t files_created;
    uint64_t stats_ok;
    uint64_t dirs_opened;
    uint64_t renames_ok;
    uint64_t temp_to_group_renames;
    uint64_t removes_ok;
    uint64_t denials_total;
    uint64_t allowlisted_enoent_total;
};

/* End-state inspection of volatile dir via confined dirfds (content-free) */
struct m15_vfs_final_state {
    bool     inspected_ok;
    bool     version_present;
    uint64_t version_size;
    bool     temp_present;
    uint64_t temp_size;
    uint32_t final_nonempty_group_files;
    uint32_t final_empty_group_files;
    uint32_t final_symlink_skipped;
    uint64_t final_group_bytes_total;
    /* Key Redmi 12 5G (sky) group presence (regular non-symlink, size > 0) */
    bool     has_bma4_platform_cfg;
    bool     has_bma4_accel_cfg;
    bool     has_lis2hh12_platform_cfg;
    bool     has_bu27030_platform_cfg;
    bool     has_qmc630x_platform_cfg;
    bool     has_mmc56x3x_platform_cfg;
    bool     has_default_accel;
    bool     has_sensors_registry;
    uint32_t key_groups_present;
    uint32_t key_groups_total;
    bool     outcome4_groups_pass;
    /* 0 = NONE, 1 = PARTIAL, 2 = PASS (never equivalent to hardware SUID) */
    int      key_groups_status;
};

struct m15_vfs_file_slot;
struct m15_vfs_dir_slot;

struct m15_vfs {
    int ro_dirfd;
    int ro_cfg_dirfd;
    int vol_dirfd;
    int vol_reg_dirfd;
    bool rw_enabled;
    size_t max_file_write;
    size_t max_total_write;
    uint32_t max_created_files;
    enum m15_vfs_err_class last_err_class;
    struct m15_vfs_stats stats;
    struct m15_vfs_file_slot *files;
    struct m15_vfs_dir_slot  *dirs;
};

struct m15_dry_run_report {
    bool sns_reg_config_ok;
    uint32_t virt_identity_ok;
    uint32_t virt_identity_total;
    bool output_path_ok;
    uint32_t config_json_count;
    bool sky_bma4_matched;
    bool sky_bu27030_matched;
    bool sky_qmc_with_nfc_matched;
    bool sky_qmc_no_nfc_mismatched;
    uint32_t props_found;
};

/* Lifecycle */
int  m15_vfs_init(struct m15_vfs *vfs,
                  const char *ro_sensors_dir,
                  const char *volatile_dir,
                  bool require_rw,
                  char *errbuf,
                  size_t errbuf_len);
void m15_vfs_destroy(struct m15_vfs *vfs);

/* Path normalization & classification (exposed for unit tests) */
int m15_vfs_normalize_path(const char *raw, char *out, size_t out_sz);
enum m15_vfs_path_kind m15_vfs_classify_path(const char *norm_path,
                                             int *virt_index_out,
                                             const char **rel_name_out,
                                             bool *in_reg_subdir_out);

/* Offline real-config dry-run validator */
int m15_vfs_dry_run_check(struct m15_vfs *vfs,
                          struct m15_dry_run_report *rep,
                          char *errbuf,
                          size_t errbuf_len);

/* Confined dirfd final-state inspection for Outcome 4 (never reads content) */
int m15_vfs_inspect_final_state(const struct m15_vfs *vfs,
                                struct m15_vfs_final_state *out);

/* Sandboxed apps_std operations (return 0 or positive errno / AEE error) */
int m15_vfs_fopen(struct m15_vfs *vfs, const char *path, const char *mode,
                  uint32_t *handle_out, char *norm_out, size_t norm_sz);
int m15_vfs_freopen(struct m15_vfs *vfs, uint32_t sin, const char *path,
                    const char *mode, uint32_t *sout_out,
                    char *norm_out, size_t norm_sz);
int m15_vfs_fclose(struct m15_vfs *vfs, uint32_t sin);
int m15_vfs_fflush(struct m15_vfs *vfs, uint32_t sin);
int m15_vfs_fread(struct m15_vfs *vfs, uint32_t sin, uint8_t *buf, uint32_t len,
                  uint32_t *bytes_read_out, uint32_t *beof_out);
int m15_vfs_fwrite(struct m15_vfs *vfs, uint32_t sin, const uint8_t *buf,
                   uint32_t len, uint32_t *bytes_written_out, uint32_t *beof_out);
int m15_vfs_fgets(struct m15_vfs *vfs, uint32_t sin, char *buf, uint32_t len,
                  uint32_t *beof_out);
int m15_vfs_fseek(struct m15_vfs *vfs, uint32_t sin, int32_t offset, uint32_t whence);
int m15_vfs_ftell(struct m15_vfs *vfs, uint32_t sin, int32_t *pos_out);
int m15_vfs_flen(struct m15_vfs *vfs, uint32_t sin, uint64_t *len_out);
int m15_vfs_fgetpos(struct m15_vfs *vfs, uint32_t sin, uint8_t *pos_buf,
                    uint32_t pos_cap, uint32_t *pos_len_out);
int m15_vfs_fsetpos(struct m15_vfs *vfs, uint32_t sin, const uint8_t *pos_buf,
                    uint32_t pos_len);
int m15_vfs_rewind(struct m15_vfs *vfs, uint32_t sin);
int m15_vfs_feof(struct m15_vfs *vfs, uint32_t sin, int32_t *beof_out);
int m15_vfs_ferror(struct m15_vfs *vfs, uint32_t sin, int32_t *err_out);
int m15_vfs_clearerr(struct m15_vfs *vfs, uint32_t sin);
int m15_vfs_ftrunc(struct m15_vfs *vfs, uint32_t sin, int32_t offset);
int m15_vfs_file_exists(struct m15_vfs *vfs, const char *path, uint8_t *exists_out,
                        char *norm_out, size_t norm_sz);
int m15_vfs_stat(struct m15_vfs *vfs, const char *path,
                 struct m15_apps_std_stat *st_out,
                 char *norm_out, size_t norm_sz);
int m15_vfs_fremove(struct m15_vfs *vfs, const char *path,
                    char *norm_out, size_t norm_sz);
int m15_vfs_frename(struct m15_vfs *vfs, const char *oldpath, const char *newpath,
                    char *old_norm, size_t old_sz, char *new_norm, size_t new_sz);
int m15_vfs_mkdir(struct m15_vfs *vfs, const char *path, uint32_t mode,
                  char *norm_out, size_t norm_sz);
int m15_vfs_rmdir(struct m15_vfs *vfs, const char *path,
                  char *norm_out, size_t norm_sz);
int m15_vfs_opendir(struct m15_vfs *vfs, const char *path, uint64_t *dir_out,
                    char *norm_out, size_t norm_sz);
int m15_vfs_closedir(struct m15_vfs *vfs, uint64_t dir_handle);
int m15_vfs_readdir(struct m15_vfs *vfs, uint64_t dir_handle,
                    struct m15_apps_std_dirent_wire *out);

#endif /* M15_VFS_H */
