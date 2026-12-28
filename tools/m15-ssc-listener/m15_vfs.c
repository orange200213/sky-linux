#define _GNU_SOURCE
#include "m15_vfs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * 7 read-only virtual identity files strictly from R1 real device evidence:
 * - out/tmp/m15-t1-r1/soc.txt
 * - out/tmp/android-live.dts (project-info/boardid = "S88029JA1")
 */
struct m15_virt_file_def {
    const char *path;
    const char *data;
    size_t len;
    uint64_t ino;
};

static const struct m15_virt_file_def g_virt_files[] = {
    { "/sys/devices/soc0/hw_platform",                              "QRD\n",        4, 0x9001 },
    { "/sys/devices/soc0/platform_subtype",                         "QRD\n",        4, 0x9002 },
    { "/sys/devices/soc0/platform_subtype_id",                      "0\n",          2, 0x9003 },
    { "/sys/devices/soc0/platform_version",                         "65536\n",      6, 0x9004 },
    { "/sys/devices/soc0/soc_id",                                   "568\n",        4, 0x9005 },
    { "/sys/devices/soc0/revision",                                 "1.0\n",        4, 0x9006 },
    { "/sys/firmware/devicetree/base/project-info/boardid",         "S88029JA1\0", 10, 0x9007 },
};

#define M15_VIRT_FILE_COUNT (sizeof(g_virt_files) / sizeof(g_virt_files[0]))
#define M15_DIR_HANDLE_BASE UINT64_C(0x20001)

struct m15_vfs_file_slot {
    bool in_use;
    bool is_virt;
    bool is_writable;
    bool is_dir_fd;
    FILE *fp;
    int dir_fd;
    const uint8_t *vdata;
    size_t vlen;
    size_t vpos;
    int veof;
    int verr;
    size_t written_bytes;
};

struct m15_vfs_dir_slot {
    bool in_use;
    DIR *dp;
    int base_dirfd;
};

static void set_err(char *buf, size_t sz, const char *msg)
{
    if (buf && sz > 0) {
        snprintf(buf, sz, "%s", msg ? msg : "error");
    }
}

static bool is_single_segment(const char *s)
{
    if (!s || s[0] == '\0')
        return false;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0)
        return false;
    if (strchr(s, '/') != NULL)
        return false;
    return true;
}

static bool is_rw_file_kind(enum m15_vfs_path_kind kind)
{
    return kind == M15_VFS_RW_VERSION_FILE ||
           kind == M15_VFS_RW_TEMP_FILE ||
           kind == M15_VFS_RW_GROUP_FILE;
}

static bool path_is_safe_volatile_prefix(const char *p)
{
    if (!p || p[0] != '/')
        return false;
    if (strncmp(p, "/tmp/", 5) != 0 && strncmp(p, "/run/", 5) != 0)
        return false;
    if (strstr(p, "/../") != NULL)
        return false;
    size_t n = strlen(p);
    if (n <= 5)
        return false;
    if (n >= 3 && strcmp(p + n - 3, "/..") == 0)
        return false;
    return true;
}

int m15_vfs_normalize_path(const char *raw, char *out, size_t out_sz)
{
    const char *segs[64];
    size_t seg_lens[64];
    size_t depth = 0;

    if (!raw || !out || out_sz < 2 || raw[0] != '/')
        return -EINVAL;

    size_t raw_len = strlen(raw);
    if (raw_len == 0 || raw_len >= M15_VFS_PATH_MAX)
        return -ENAMETOOLONG;

    const char *p = raw;
    while (*p) {
        while (*p == '/')
            p++;
        if (*p == '\0')
            break;
        const char *start = p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - start);
        if (len == 1 && start[0] == '.') {
            continue;
        }
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            if (depth == 0)
                return -EACCES;
            depth--;
            continue;
        }
        if (depth >= 64)
            return -ENAMETOOLONG;
        segs[depth] = start;
        seg_lens[depth] = len;
        depth++;
    }

    if (depth == 0) {
        out[0] = '/';
        out[1] = '\0';
        return 0;
    }

    size_t pos = 0;
    for (size_t i = 0; i < depth; i++) {
        if (pos + 1 + seg_lens[i] + 1 > out_sz)
            return -ENAMETOOLONG;
        out[pos++] = '/';
        memcpy(out + pos, segs[i], seg_lens[i]);
        pos += seg_lens[i];
    }
    out[pos] = '\0';
    return 0;
}

enum m15_vfs_path_kind m15_vfs_classify_path(const char *norm_path,
                                             int *virt_index_out,
                                             const char **rel_name_out,
                                             bool *in_reg_subdir_out)
{
    if (virt_index_out)
        *virt_index_out = -1;
    if (rel_name_out)
        *rel_name_out = NULL;
    if (in_reg_subdir_out)
        *in_reg_subdir_out = false;

    if (!norm_path || norm_path[0] != '/')
        return M15_VFS_DENY;

    /* 1. 7 exact virtual read-only identity files */
    for (size_t i = 0; i < M15_VIRT_FILE_COUNT; i++) {
        if (strcmp(norm_path, g_virt_files[i].path) == 0) {
            if (virt_index_out)
                *virt_index_out = (int)i;
            return M15_VFS_VIRT_RO_FILE;
        }
    }

    /* 2. Real read-only sensor configs under /vendor/etc/sensors and /system/etc/sensors */
    static const char *const ro_prefixes[] = {
        "/vendor/etc/sensors/",
        "/system/etc/sensors/"
    };
    for (size_t i = 0; i < 2; i++) {
        size_t plen = strlen(ro_prefixes[i]);
        if (strncmp(norm_path, ro_prefixes[i], plen) == 0) {
            const char *rest = norm_path + plen;
            if (strcmp(rest, "sns_reg_config") == 0) {
                if (rel_name_out)
                    *rel_name_out = "sns_reg_config";
                return M15_VFS_RO_FILE;
            }
            if (strcmp(rest, "config") == 0) {
                if (rel_name_out)
                    *rel_name_out = ".";
                return M15_VFS_RO_DIR;
            }
            if (strncmp(rest, "config/", 7) == 0) {
                const char *fname = rest + 7;
                if (is_single_segment(fname)) {
                    if (rel_name_out)
                        *rel_name_out = fname;
                    if (in_reg_subdir_out)
                        *in_reg_subdir_out = true;
                    return M15_VFS_RO_FILE;
                }
            }
            return M15_VFS_DENY;
        }
    }

    /* 3. Private volatile RW registry sandbox (/mnt/vendor/persist/sensors/registry) */
    static const char rw_root[] = "/mnt/vendor/persist/sensors/registry";
    size_t rw_len = sizeof(rw_root) - 1;
    if (strcmp(norm_path, rw_root) == 0) {
        if (rel_name_out)
            *rel_name_out = ".";
        return M15_VFS_RW_DIR;
    }
    if (strncmp(norm_path, rw_root, rw_len) == 0 && norm_path[rw_len] == '/') {
        const char *rest = norm_path + rw_len + 1;
        if (strcmp(rest, "sns_reg_version") == 0) {
            if (rel_name_out)
                *rel_name_out = "sns_reg_version";
            return M15_VFS_RW_VERSION_FILE;
        }
        /* R4 narrow expansion: exact temp.json staging file under volatile root only */
        if (strcmp(rest, "temp.json") == 0) {
            if (rel_name_out)
                *rel_name_out = "temp.json";
            return M15_VFS_RW_TEMP_FILE;
        }
        if (strcmp(rest, "registry") == 0) {
            if (rel_name_out)
                *rel_name_out = ".";
            if (in_reg_subdir_out)
                *in_reg_subdir_out = true;
            return M15_VFS_RW_DIR;
        }
        if (strncmp(rest, "registry/", 9) == 0) {
            const char *fname = rest + 9;
            if (is_single_segment(fname)) {
                if (rel_name_out)
                    *rel_name_out = fname;
                if (in_reg_subdir_out)
                    *in_reg_subdir_out = true;
                return M15_VFS_RW_GROUP_FILE;
            }
        }
    }

    return M15_VFS_DENY;
}

static bool parse_fopen_mode(const char *mode, int *oflags_out, bool *writable_out,
                             bool *append_out, bool *create_out)
{
    if (!mode || mode[0] == '\0')
        return false;

    bool has_plus = (strchr(mode, '+') != NULL);
    int flags = O_CLOEXEC | O_NOFOLLOW;
    bool writable = false;
    bool append = false;
    bool create = false;

    switch (mode[0]) {
    case 'r':
        flags |= has_plus ? O_RDWR : O_RDONLY;
        writable = has_plus;
        break;
    case 'w':
        flags |= (has_plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
        writable = true;
        create = true;
        break;
    case 'a':
        flags |= (has_plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
        writable = true;
        append = true;
        create = true;
        break;
    default:
        return false;
    }

    /* Validate only standard mode characters */
    for (const char *p = mode + 1; *p; p++) {
        if (*p != 'b' && *p != '+' && *p != 'e' && *p != 'x')
            return false;
    }

    *oflags_out = flags;
    *writable_out = writable;
    *append_out = append;
    *create_out = create;
    return true;
}

int m15_vfs_init(struct m15_vfs *vfs,
                 const char *ro_sensors_dir,
                 const char *volatile_dir,
                 bool require_rw,
                 char *errbuf,
                 size_t errbuf_len)
{
    if (!vfs || !ro_sensors_dir || ro_sensors_dir[0] == '\0') {
        set_err(errbuf, errbuf_len, "missing ro_sensors_dir");
        return -EINVAL;
    }

    memset(vfs, 0, sizeof(*vfs));
    vfs->ro_dirfd = -1;
    vfs->ro_cfg_dirfd = -1;
    vfs->vol_dirfd = -1;
    vfs->vol_reg_dirfd = -1;
    vfs->max_file_write = M15_VFS_MAX_FILE_WRITE;
    vfs->max_total_write = M15_VFS_MAX_TOTAL_WRITE;
    vfs->max_created_files = M15_VFS_MAX_CREATED_FILES;

    vfs->files = calloc(M15_VFS_MAX_OPEN_FILES, sizeof(*vfs->files));
    vfs->dirs = calloc(M15_VFS_MAX_OPEN_DIRS, sizeof(*vfs->dirs));
    if (!vfs->files || !vfs->dirs) {
        set_err(errbuf, errbuf_len, "out of memory allocating handle tables");
        m15_vfs_destroy(vfs);
        return -ENOMEM;
    }

    /* Open read-only sensors dir without following symlinks */
    vfs->ro_dirfd = open(ro_sensors_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (vfs->ro_dirfd < 0) {
        int e = errno;
        if (errbuf && errbuf_len > 0)
            snprintf(errbuf, errbuf_len, "open ro_sensors_dir failed: %s", strerror(e));
        m15_vfs_destroy(vfs);
        return -e;
    }

    /* Verify sns_reg_config exists as a regular non-symlink file */
    int cfg_fd = openat(vfs->ro_dirfd, "sns_reg_config", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (cfg_fd < 0) {
        int e = errno;
        if (errbuf && errbuf_len > 0)
            snprintf(errbuf, errbuf_len, "sns_reg_config missing/symlink in ro_sensors_dir: %s", strerror(e));
        m15_vfs_destroy(vfs);
        return -e;
    }
    struct stat cfg_st;
    if (fstat(cfg_fd, &cfg_st) != 0 || !S_ISREG(cfg_st.st_mode)) {
        close(cfg_fd);
        set_err(errbuf, errbuf_len, "sns_reg_config is not a regular file");
        m15_vfs_destroy(vfs);
        return -EINVAL;
    }
    close(cfg_fd);

    /* Open read-only config/ subdirectory */
    vfs->ro_cfg_dirfd = openat(vfs->ro_dirfd, "config", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (vfs->ro_cfg_dirfd < 0) {
        int e = errno;
        if (errbuf && errbuf_len > 0)
            snprintf(errbuf, errbuf_len, "config/ subdir missing/symlink in ro_sensors_dir: %s", strerror(e));
        m15_vfs_destroy(vfs);
        return -e;
    }

    if (volatile_dir && volatile_dir[0] != '\0') {
        if (!path_is_safe_volatile_prefix(volatile_dir)) {
            set_err(errbuf, errbuf_len, "volatile_dir must be a private path under /tmp/ or /run/ without '..'");
            m15_vfs_destroy(vfs);
            return -EACCES;
        }

        vfs->vol_dirfd = open(volatile_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (vfs->vol_dirfd < 0) {
            int e = errno;
            if (errbuf && errbuf_len > 0)
                snprintf(errbuf, errbuf_len, "open volatile_dir failed: %s", strerror(e));
            m15_vfs_destroy(vfs);
            return -e;
        }

        /* Ensure volatile_dir and ro_sensors_dir are distinct directories */
        struct stat st_ro, st_vol;
        if (fstat(vfs->ro_dirfd, &st_ro) != 0 || fstat(vfs->vol_dirfd, &st_vol) != 0) {
            int e = errno;
            set_err(errbuf, errbuf_len, "fstat ro/volatile dirs failed");
            m15_vfs_destroy(vfs);
            return -e;
        }
        if (st_ro.st_dev == st_vol.st_dev && st_ro.st_ino == st_vol.st_ino) {
            set_err(errbuf, errbuf_len, "volatile_dir must not be the same directory as ro_sensors_dir");
            m15_vfs_destroy(vfs);
            return -EACCES;
        }

        /* Ensure <volatile_dir>/registry exists (private 0700) */
        if (mkdirat(vfs->vol_dirfd, "registry", 0700) != 0 && errno != EEXIST) {
            int e = errno;
            if (errbuf && errbuf_len > 0)
                snprintf(errbuf, errbuf_len, "mkdir volatile/registry failed: %s", strerror(e));
            m15_vfs_destroy(vfs);
            return -e;
        }

        vfs->vol_reg_dirfd = openat(vfs->vol_dirfd, "registry", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (vfs->vol_reg_dirfd < 0) {
            int e = errno;
            if (errbuf && errbuf_len > 0)
                snprintf(errbuf, errbuf_len, "open volatile/registry failed (symlink rejected): %s", strerror(e));
            m15_vfs_destroy(vfs);
            return -e;
        }
        vfs->rw_enabled = true;
    } else if (require_rw) {
        set_err(errbuf, errbuf_len, "volatile_dir is required in live mode");
        m15_vfs_destroy(vfs);
        return -EINVAL;
    }

    return 0;
}

void m15_vfs_destroy(struct m15_vfs *vfs)
{
    if (!vfs)
        return;

    if (vfs->files) {
        for (size_t i = 0; i < M15_VFS_MAX_OPEN_FILES; i++) {
            if (vfs->files[i].in_use) {
                if (vfs->files[i].fp)
                    fclose(vfs->files[i].fp);
                if (vfs->files[i].dir_fd >= 0 && vfs->files[i].is_dir_fd)
                    close(vfs->files[i].dir_fd);
            }
        }
        free(vfs->files);
        vfs->files = NULL;
    }

    if (vfs->dirs) {
        for (size_t i = 0; i < M15_VFS_MAX_OPEN_DIRS; i++) {
            if (vfs->dirs[i].in_use && vfs->dirs[i].dp)
                closedir(vfs->dirs[i].dp);
        }
        free(vfs->dirs);
        vfs->dirs = NULL;
    }

    if (vfs->vol_reg_dirfd >= 0) {
        close(vfs->vol_reg_dirfd);
        vfs->vol_reg_dirfd = -1;
    }
    if (vfs->vol_dirfd >= 0) {
        close(vfs->vol_dirfd);
        vfs->vol_dirfd = -1;
    }
    if (vfs->ro_cfg_dirfd >= 0) {
        close(vfs->ro_cfg_dirfd);
        vfs->ro_cfg_dirfd = -1;
    }
    if (vfs->ro_dirfd >= 0) {
        close(vfs->ro_dirfd);
        vfs->ro_dirfd = -1;
    }
    vfs->rw_enabled = false;
}

static struct m15_vfs_file_slot *get_file_slot(struct m15_vfs *vfs, uint32_t handle)
{
    if (!vfs || !vfs->files || handle == 0 || handle > M15_VFS_MAX_OPEN_FILES)
        return NULL;
    struct m15_vfs_file_slot *slot = &vfs->files[handle - 1];
    return slot->in_use ? slot : NULL;
}

static int alloc_file_slot(struct m15_vfs *vfs, uint32_t *handle_out)
{
    for (uint32_t i = 0; i < M15_VFS_MAX_OPEN_FILES; i++) {
        if (!vfs->files[i].in_use) {
            memset(&vfs->files[i], 0, sizeof(vfs->files[i]));
            vfs->files[i].dir_fd = -1;
            *handle_out = i + 1;
            return 0;
        }
    }
    vfs->last_err_class = M15_ERR_SANDBOX_DENY;
    vfs->stats.denials_total++;
    return M15_AEE_ENOMEMORY;
}

static void free_file_slot(struct m15_vfs_file_slot *slot)
{
    if (!slot || !slot->in_use)
        return;
    if (slot->fp) {
        fclose(slot->fp);
        slot->fp = NULL;
    }
    if (slot->is_dir_fd && slot->dir_fd >= 0) {
        close(slot->dir_fd);
        slot->dir_fd = -1;
    }
    memset(slot, 0, sizeof(*slot));
    slot->dir_fd = -1;
}

static int open_into_slot(struct m15_vfs *vfs, struct m15_vfs_file_slot *slot,
                          const char *path, const char *mode,
                          char *norm_out, size_t norm_sz)
{
    vfs->last_err_class = M15_ERR_NONE;

    char norm[M15_VFS_PATH_MAX];
    int nrc = m15_vfs_normalize_path(path, norm, sizeof(norm));
    if (nrc != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.opens_denied++;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (norm_out && norm_sz > 0)
        snprintf(norm_out, norm_sz, "%s", norm);

    int oflags = 0;
    bool writable = false, append = false, create = false;
    if (!parse_fopen_mode(mode, &oflags, &writable, &append, &create)) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.opens_denied++;
        vfs->stats.denials_total++;
        return M15_AEE_EINVAL;
    }
    (void)append;

    int virt_idx = -1;
    const char *rel = NULL;
    bool in_sub = false;
    enum m15_vfs_path_kind kind = m15_vfs_classify_path(norm, &virt_idx, &rel, &in_sub);

    if (kind == M15_VFS_DENY) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.opens_denied++;
        vfs->stats.denials_total++;
        return M15_AEE_ENOSUCH;
    }

    if (kind == M15_VFS_VIRT_RO_FILE) {
        if (writable) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.opens_denied++;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        slot->in_use = true;
        slot->is_virt = true;
        slot->is_writable = false;
        slot->is_dir_fd = false;
        slot->dir_fd = -1;
        slot->vdata = (const uint8_t *)g_virt_files[virt_idx].data;
        slot->vlen = g_virt_files[virt_idx].len;
        slot->vpos = 0;
        slot->veof = 0;
        slot->verr = 0;
        vfs->stats.opens_ok++;
        vfs->stats.opens_virt_id++;
        return 0;
    }

    if (kind == M15_VFS_RO_FILE || kind == M15_VFS_RO_DIR) {
        if (writable) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.opens_denied++;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        int base_fd = (kind == M15_VFS_RO_DIR || in_sub) ? vfs->ro_cfg_dirfd : vfs->ro_dirfd;
        int fd = openat(base_fd, rel, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            int e = errno;
            if (e == ELOOP) {
                vfs->last_err_class = M15_ERR_SANDBOX_DENY;
                vfs->stats.opens_denied++;
                vfs->stats.denials_total++;
                return M15_AEE_EACCES;
            }
            if (e == ENOENT) {
                vfs->last_err_class = M15_ERR_ALLOWLIST_ENOENT;
                vfs->stats.allowlisted_enoent_total++;
            } else {
                vfs->last_err_class = M15_ERR_OS_ERR;
            }
            return e;
        }
        struct stat st;
        if (fstat(fd, &st) != 0) {
            int e = errno;
            close(fd);
            vfs->last_err_class = M15_ERR_OS_ERR;
            return e;
        }
        if (S_ISDIR(st.st_mode)) {
            slot->in_use = true;
            slot->is_dir_fd = true;
            slot->dir_fd = fd;
            vfs->stats.opens_ok++;
            vfs->stats.opens_ro_cfg++;
            return 0;
        }
        if (!S_ISREG(st.st_mode)) {
            close(fd);
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.opens_denied++;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        FILE *fp = fdopen(fd, "rb");
        if (!fp) {
            int e = errno;
            close(fd);
            vfs->last_err_class = M15_ERR_OS_ERR;
            return e;
        }
        slot->in_use = true;
        slot->fp = fp;
        slot->dir_fd = -1;
        vfs->stats.opens_ok++;
        vfs->stats.opens_ro_cfg++;
        return 0;
    }

    /* RW paths (volatile sandbox only) */
    if (!vfs->rw_enabled) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.opens_denied++;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }

    int base_fd = in_sub ? vfs->vol_reg_dirfd : vfs->vol_dirfd;
    if (kind == M15_VFS_RW_DIR) {
        if (writable) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.opens_denied++;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        int fd = openat(base_fd, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            vfs->last_err_class = M15_ERR_OS_ERR;
            return errno;
        }
        slot->in_use = true;
        slot->is_dir_fd = true;
        slot->dir_fd = fd;
        vfs->stats.opens_ok++;
        vfs->stats.opens_rw++;
        return 0;
    }

    /* RW files: M15_VFS_RW_VERSION_FILE, M15_VFS_RW_TEMP_FILE, M15_VFS_RW_GROUP_FILE */
    bool existed = false;
    struct stat pre_st;
    if (fstatat(base_fd, rel, &pre_st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(pre_st.st_mode) || !S_ISREG(pre_st.st_mode)) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.opens_denied++;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        existed = true;
    } else if (create && vfs->stats.files_created >= vfs->max_created_files) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.opens_denied++;
        vfs->stats.denials_total++;
        return M15_AEE_ENOSPC;
    }

    int fd = openat(base_fd, rel, oflags, 0600);
    if (fd < 0) {
        int e = errno;
        if (e == ELOOP) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.opens_denied++;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        if (e == ENOENT) {
            vfs->last_err_class = M15_ERR_ALLOWLIST_ENOENT;
            vfs->stats.allowlisted_enoent_total++;
        } else {
            vfs->last_err_class = M15_ERR_OS_ERR;
        }
        return e;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.opens_denied++;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }

    FILE *fp = fdopen(fd, mode);
    if (!fp) {
        int e = errno;
        close(fd);
        vfs->last_err_class = M15_ERR_OS_ERR;
        return e;
    }

    if (!existed && create)
        vfs->stats.files_created++;

    slot->in_use = true;
    slot->is_writable = writable;
    slot->fp = fp;
    slot->dir_fd = -1;
    slot->written_bytes = (st.st_size > 0) ? (size_t)st.st_size : 0;
    vfs->stats.opens_ok++;
    vfs->stats.opens_rw++;
    if (kind == M15_VFS_RW_VERSION_FILE)
        vfs->stats.opens_rw_version++;
    else if (kind == M15_VFS_RW_TEMP_FILE)
        vfs->stats.opens_rw_temp++;
    else if (kind == M15_VFS_RW_GROUP_FILE)
        vfs->stats.opens_rw_group++;
    return 0;
}

int m15_vfs_fopen(struct m15_vfs *vfs, const char *path, const char *mode,
                  uint32_t *handle_out, char *norm_out, size_t norm_sz)
{
    if (!vfs || !path || !mode || !handle_out)
        return M15_AEE_EBADPARM;

    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    uint32_t h = 0;
    int rc = alloc_file_slot(vfs, &h);
    if (rc != 0)
        return rc;

    rc = open_into_slot(vfs, &vfs->files[h - 1], path, mode, norm_out, norm_sz);
    if (rc != 0) {
        free_file_slot(&vfs->files[h - 1]);
        return rc;
    }
    *handle_out = h;
    return 0;
}

int m15_vfs_freopen(struct m15_vfs *vfs, uint32_t sin, const char *path,
                    const char *mode, uint32_t *sout_out,
                    char *norm_out, size_t norm_sz)
{
    if (!vfs || !path || !mode || !sout_out)
        return M15_AEE_EBADPARM;

    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EBADF;
    }

    free_file_slot(slot);
    int rc = open_into_slot(vfs, slot, path, mode, norm_out, norm_sz);
    if (rc != 0)
        return rc;
    *sout_out = sin;
    return 0;
}

int m15_vfs_fclose(struct m15_vfs *vfs, uint32_t sin)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    free_file_slot(slot);
    return 0;
}

int m15_vfs_fflush(struct m15_vfs *vfs, uint32_t sin)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (slot->is_virt || slot->is_dir_fd)
        return 0;
    if (fflush(slot->fp) != 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno ? errno : M15_AEE_EFAILED;
    }
    return 0;
}

int m15_vfs_fread(struct m15_vfs *vfs, uint32_t sin, uint8_t *buf, uint32_t len,
                  uint32_t *bytes_read_out, uint32_t *beof_out)
{
    if (!vfs || !bytes_read_out || !beof_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }

    *bytes_read_out = 0;
    *beof_out = 0;
    if (len == 0)
        return 0;
    if (!buf)
        return M15_AEE_EBADPARM;
    if (slot->is_dir_fd) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return EISDIR;
    }

    if (slot->is_virt) {
        size_t avail = (slot->vpos < slot->vlen) ? (slot->vlen - slot->vpos) : 0;
        size_t take = (len < avail) ? (size_t)len : avail;
        if (take > 0) {
            memcpy(buf, slot->vdata + slot->vpos, take);
            slot->vpos += take;
        }
        if (take < len) {
            slot->veof = 1;
            *beof_out = 1;
        }
        *bytes_read_out = (uint32_t)take;
        vfs->stats.reads++;
        vfs->stats.bytes_read += take;
        return 0;
    }

    size_t n = fread(buf, 1, len, slot->fp);
    if (n < len) {
        if (feof(slot->fp)) {
            *beof_out = 1;
            clearerr(slot->fp);
        } else if (ferror(slot->fp)) {
            vfs->last_err_class = M15_ERR_OS_ERR;
            return errno ? errno : M15_AEE_EFAILED;
        }
    }
    *bytes_read_out = (uint32_t)n;
    vfs->stats.reads++;
    vfs->stats.bytes_read += n;
    return 0;
}

int m15_vfs_fwrite(struct m15_vfs *vfs, uint32_t sin, const uint8_t *buf,
                   uint32_t len, uint32_t *bytes_written_out, uint32_t *beof_out)
{
    if (!vfs || !bytes_written_out || !beof_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (!slot->is_writable || slot->is_virt || slot->is_dir_fd || !slot->fp) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }

    *bytes_written_out = 0;
    *beof_out = 0;
    if (len == 0)
        return 0;
    if (!buf)
        return M15_AEE_EBADPARM;

    if (len > vfs->max_file_write ||
        slot->written_bytes > vfs->max_file_write - len ||
        vfs->stats.bytes_written > vfs->max_total_write - len) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_ENOSPC;
    }

    size_t n = fwrite(buf, 1, len, slot->fp);
    if (n < len && ferror(slot->fp)) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno ? errno : M15_AEE_EFAILED;
    }

    slot->written_bytes += n;
    vfs->stats.writes++;
    vfs->stats.bytes_written += n;
    *bytes_written_out = (uint32_t)n;
    *beof_out = (n < len) ? 1U : 0U;
    return 0;
}

int m15_vfs_fgets(struct m15_vfs *vfs, uint32_t sin, char *buf, uint32_t len,
                  uint32_t *beof_out)
{
    if (!vfs || !beof_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (!buf || len == 0)
        return M15_AEE_EBADPARM;
    if (slot->is_dir_fd) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return EISDIR;
    }

    *beof_out = 0;
    buf[0] = '\0';

    if (slot->is_virt) {
        if (slot->vpos >= slot->vlen) {
            slot->veof = 1;
            *beof_out = 1;
            return 0;
        }
        size_t i = 0;
        while (i + 1 < len && slot->vpos < slot->vlen) {
            char c = (char)slot->vdata[slot->vpos++];
            buf[i++] = c;
            if (c == '\n')
                break;
        }
        buf[i] = '\0';
        vfs->stats.reads++;
        vfs->stats.bytes_read += i;
        return 0;
    }

    if (!fgets(buf, (int)len, slot->fp)) {
        if (ferror(slot->fp)) {
            vfs->last_err_class = M15_ERR_OS_ERR;
            return errno ? errno : M15_AEE_EFAILED;
        }
        *beof_out = 1;
        buf[0] = '\0';
        return 0;
    }
    vfs->stats.reads++;
    vfs->stats.bytes_read += strlen(buf);
    return 0;
}

int m15_vfs_fseek(struct m15_vfs *vfs, uint32_t sin, int32_t offset, uint32_t whence)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (slot->is_dir_fd) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return EISDIR;
    }

    int std_whence;
    if (whence == 0)
        std_whence = SEEK_SET;
    else if (whence == 1)
        std_whence = SEEK_CUR;
    else if (whence == 2)
        std_whence = SEEK_END;
    else
        return M15_AEE_EINVAL;

    if (slot->is_virt) {
        int64_t base = 0;
        if (std_whence == SEEK_CUR)
            base = (int64_t)slot->vpos;
        else if (std_whence == SEEK_END)
            base = (int64_t)slot->vlen;
        int64_t target = base + (int64_t)offset;
        if (target < 0 || (uint64_t)target > slot->vlen)
            return M15_AEE_EINVAL;
        slot->vpos = (size_t)target;
        slot->veof = 0;
        return 0;
    }

    if (fseek(slot->fp, (long)offset, std_whence) != 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno ? errno : M15_AEE_EFAILED;
    }
    return 0;
}

int m15_vfs_ftell(struct m15_vfs *vfs, uint32_t sin, int32_t *pos_out)
{
    if (!vfs || !pos_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (slot->is_dir_fd)
        return EISDIR;

    if (slot->is_virt) {
        *pos_out = (int32_t)slot->vpos;
        return 0;
    }

    long pos = ftell(slot->fp);
    if (pos < 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno ? errno : M15_AEE_EFAILED;
    }
    *pos_out = (int32_t)pos;
    return 0;
}

int m15_vfs_flen(struct m15_vfs *vfs, uint32_t sin, uint64_t *len_out)
{
    if (!vfs || !len_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }

    if (slot->is_virt) {
        *len_out = (uint64_t)slot->vlen;
        return 0;
    }

    int fd = slot->is_dir_fd ? slot->dir_fd : fileno(slot->fp);
    if (slot->fp && slot->is_writable)
        fflush(slot->fp);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno ? errno : M15_AEE_EFAILED;
    }
    *len_out = (st.st_size >= 0) ? (uint64_t)st.st_size : 0;
    return 0;
}

int m15_vfs_fgetpos(struct m15_vfs *vfs, uint32_t sin, uint8_t *pos_buf,
                    uint32_t pos_cap, uint32_t *pos_len_out)
{
    if (!vfs || !pos_buf || !pos_len_out || pos_cap < 8)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (slot->is_dir_fd)
        return EISDIR;

    int64_t pos = 0;
    if (slot->is_virt) {
        pos = (int64_t)slot->vpos;
    } else {
        long lp = ftell(slot->fp);
        if (lp < 0)
            return errno ? errno : M15_AEE_EFAILED;
        pos = (int64_t)lp;
    }
    memcpy(pos_buf, &pos, sizeof(pos));
    *pos_len_out = sizeof(pos);
    return 0;
}

int m15_vfs_fsetpos(struct m15_vfs *vfs, uint32_t sin, const uint8_t *pos_buf,
                    uint32_t pos_len)
{
    if (!vfs || !pos_buf || pos_len < 8)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (slot->is_dir_fd)
        return EISDIR;

    int64_t pos = 0;
    memcpy(&pos, pos_buf, sizeof(pos));
    if (pos < 0)
        return M15_AEE_EINVAL;
    if (slot->is_virt) {
        if ((uint64_t)pos > slot->vlen)
            return M15_AEE_EINVAL;
        slot->vpos = (size_t)pos;
        slot->veof = 0;
        return 0;
    }
    if (fseek(slot->fp, (long)pos, SEEK_SET) != 0)
        return errno ? errno : M15_AEE_EFAILED;
    return 0;
}

int m15_vfs_rewind(struct m15_vfs *vfs, uint32_t sin)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot)
        return M15_AEE_EBADF;
    if (slot->is_dir_fd)
        return EISDIR;
    if (slot->is_virt) {
        slot->vpos = 0;
        slot->veof = 0;
        slot->verr = 0;
        return 0;
    }
    rewind(slot->fp);
    return 0;
}

int m15_vfs_feof(struct m15_vfs *vfs, uint32_t sin, int32_t *beof_out)
{
    if (!vfs || !beof_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot)
        return M15_AEE_EBADF;
    if (slot->is_virt) {
        *beof_out = slot->veof;
        return 0;
    }
    if (slot->is_dir_fd) {
        *beof_out = 0;
        return 0;
    }
    *beof_out = feof(slot->fp) ? 1 : 0;
    return 0;
}

int m15_vfs_ferror(struct m15_vfs *vfs, uint32_t sin, int32_t *err_out)
{
    if (!vfs || !err_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot)
        return M15_AEE_EBADF;
    if (slot->is_virt) {
        *err_out = slot->verr;
        return 0;
    }
    if (slot->is_dir_fd) {
        *err_out = 0;
        return 0;
    }
    *err_out = ferror(slot->fp) ? 1 : 0;
    return 0;
}

int m15_vfs_clearerr(struct m15_vfs *vfs, uint32_t sin)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot)
        return M15_AEE_EBADF;
    if (slot->is_virt) {
        slot->veof = 0;
        slot->verr = 0;
        return 0;
    }
    if (slot->fp)
        clearerr(slot->fp);
    return 0;
}

int m15_vfs_ftrunc(struct m15_vfs *vfs, uint32_t sin, int32_t offset)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_file_slot *slot = get_file_slot(vfs, sin);
    if (!slot) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return M15_AEE_EBADF;
    }
    if (!slot->is_writable || slot->is_virt || slot->is_dir_fd || !slot->fp) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (offset < 0 || (size_t)offset > vfs->max_file_write) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EINVAL;
    }
    fflush(slot->fp);
    if (ftruncate(fileno(slot->fp), (off_t)offset) != 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno ? errno : M15_AEE_EFAILED;
    }
    return 0;
}

static void fill_apps_std_stat_from_host(const struct stat *st,
                                         struct m15_apps_std_stat *out)
{
    memset(out, 0, sizeof(*out));
    out->tsz = 0;
    out->dev = (uint64_t)st->st_dev;
    out->ino = (uint64_t)st->st_ino;
    out->mode = (uint32_t)st->st_mode;
    out->nlink = (uint32_t)st->st_nlink;
    out->rdev = (uint64_t)st->st_rdev;
    out->size = (st->st_size >= 0) ? (uint64_t)st->st_size : 0;
    out->atime = (int64_t)st->st_atim.tv_sec;
    out->atimensec = (int64_t)st->st_atim.tv_nsec;
    out->mtime = (int64_t)st->st_mtim.tv_sec;
    out->mtimensec = (int64_t)st->st_mtim.tv_nsec;
    out->ctime = (int64_t)st->st_ctim.tv_sec;
    out->ctimensec = (int64_t)st->st_ctim.tv_nsec;
}

int m15_vfs_stat(struct m15_vfs *vfs, const char *path,
                 struct m15_apps_std_stat *st_out,
                 char *norm_out, size_t norm_sz)
{
    if (!vfs || !path || !st_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;

    char norm[M15_VFS_PATH_MAX];
    if (m15_vfs_normalize_path(path, norm, sizeof(norm)) != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (norm_out && norm_sz > 0)
        snprintf(norm_out, norm_sz, "%s", norm);

    int virt_idx = -1;
    const char *rel = NULL;
    bool in_sub = false;
    enum m15_vfs_path_kind kind = m15_vfs_classify_path(norm, &virt_idx, &rel, &in_sub);

    if (kind == M15_VFS_DENY) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_ENOSUCH;
    }

    if (kind == M15_VFS_VIRT_RO_FILE) {
        memset(st_out, 0, sizeof(*st_out));
        st_out->dev = 1;
        st_out->ino = g_virt_files[virt_idx].ino;
        st_out->mode = S_IFREG | 0444;
        st_out->nlink = 1;
        st_out->size = (uint64_t)g_virt_files[virt_idx].len;
        vfs->stats.stats_ok++;
        return 0;
    }

    int base_fd = -1;
    if (kind == M15_VFS_RO_FILE || kind == M15_VFS_RO_DIR) {
        base_fd = (kind == M15_VFS_RO_DIR || in_sub) ? vfs->ro_cfg_dirfd : vfs->ro_dirfd;
    } else {
        if (!vfs->rw_enabled) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        base_fd = in_sub ? vfs->vol_reg_dirfd : vfs->vol_dirfd;
    }

    struct stat st;
    if (fstatat(base_fd, rel, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        if (e == ENOENT) {
            vfs->last_err_class = M15_ERR_ALLOWLIST_ENOENT;
            vfs->stats.allowlisted_enoent_total++;
        } else {
            vfs->last_err_class = M15_ERR_OS_ERR;
        }
        return e ? e : M15_AEE_ENOSUCH;
    }
    if (S_ISLNK(st.st_mode)) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    fill_apps_std_stat_from_host(&st, st_out);
    vfs->stats.stats_ok++;
    return 0;
}

int m15_vfs_file_exists(struct m15_vfs *vfs, const char *path, uint8_t *exists_out,
                        char *norm_out, size_t norm_sz)
{
    if (!vfs || !path || !exists_out)
        return M15_AEE_EBADPARM;

    struct m15_apps_std_stat st;
    int rc = m15_vfs_stat(vfs, path, &st, norm_out, norm_sz);
    *exists_out = (rc == 0) ? 1U : 0U;
    return 0;
}

int m15_vfs_fremove(struct m15_vfs *vfs, const char *path,
                    char *norm_out, size_t norm_sz)
{
    if (!vfs || !path)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;

    char norm[M15_VFS_PATH_MAX];
    if (m15_vfs_normalize_path(path, norm, sizeof(norm)) != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (norm_out && norm_sz > 0)
        snprintf(norm_out, norm_sz, "%s", norm);

    const char *rel = NULL;
    bool in_sub = false;
    enum m15_vfs_path_kind kind = m15_vfs_classify_path(norm, NULL, &rel, &in_sub);
    if (!is_rw_file_kind(kind) || !vfs->rw_enabled) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }

    int base_fd = in_sub ? vfs->vol_reg_dirfd : vfs->vol_dirfd;
    struct stat st;
    if (fstatat(base_fd, rel, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        if (e == ENOENT) {
            vfs->last_err_class = M15_ERR_ALLOWLIST_ENOENT;
            vfs->stats.allowlisted_enoent_total++;
        } else {
            vfs->last_err_class = M15_ERR_OS_ERR;
        }
        return e;
    }
    if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (unlinkat(base_fd, rel, 0) != 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno;
    }
    vfs->stats.removes_ok++;
    return 0;
}

int m15_vfs_frename(struct m15_vfs *vfs, const char *oldpath, const char *newpath,
                    char *old_norm, size_t old_sz, char *new_norm, size_t new_sz)
{
    if (!vfs || !oldpath || !newpath)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;

    char nold[M15_VFS_PATH_MAX];
    char nnew[M15_VFS_PATH_MAX];
    if (m15_vfs_normalize_path(oldpath, nold, sizeof(nold)) != 0 ||
        m15_vfs_normalize_path(newpath, nnew, sizeof(nnew)) != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (old_norm && old_sz > 0)
        snprintf(old_norm, old_sz, "%s", nold);
    if (new_norm && new_sz > 0)
        snprintf(new_norm, new_sz, "%s", nnew);

    const char *old_rel = NULL, *new_rel = NULL;
    bool old_sub = false, new_sub = false;
    enum m15_vfs_path_kind kold = m15_vfs_classify_path(nold, NULL, &old_rel, &old_sub);
    enum m15_vfs_path_kind knew = m15_vfs_classify_path(nnew, NULL, &new_rel, &new_sub);

    /*
     * Strict R4 rename policy:
     *   - Allowed: temp.json -> registry/<group> (atomic commit)
     *   - Allowed: registry/<g1> -> registry/<g2> (in-subdir group update)
     *   - Denied : reverse rename (registry/<g> -> temp.json), any rename
     *              involving sns_reg_version, temp.json -> temp.json, RO files,
     *              or anything outside the volatile sandbox.
     */
    bool allowed_pair =
        (kold == M15_VFS_RW_TEMP_FILE && knew == M15_VFS_RW_GROUP_FILE) ||
        (kold == M15_VFS_RW_GROUP_FILE && knew == M15_VFS_RW_GROUP_FILE);

    if (!vfs->rw_enabled || !allowed_pair) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }

    int old_base = old_sub ? vfs->vol_reg_dirfd : vfs->vol_dirfd;
    int new_base = new_sub ? vfs->vol_reg_dirfd : vfs->vol_dirfd;

    struct stat st;
    if (fstatat(old_base, old_rel, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        if (e == ENOENT) {
            vfs->last_err_class = M15_ERR_ALLOWLIST_ENOENT;
            vfs->stats.allowlisted_enoent_total++;
        } else {
            vfs->last_err_class = M15_ERR_OS_ERR;
        }
        return e;
    }
    if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (fstatat(new_base, new_rel, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
    }

    if (renameat(old_base, old_rel, new_base, new_rel) != 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno;
    }
    vfs->stats.renames_ok++;
    if (kold == M15_VFS_RW_TEMP_FILE && knew == M15_VFS_RW_GROUP_FILE)
        vfs->stats.temp_to_group_renames++;
    return 0;
}

int m15_vfs_mkdir(struct m15_vfs *vfs, const char *path, uint32_t mode,
                  char *norm_out, size_t norm_sz)
{
    (void)mode;
    if (!vfs || !path)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;

    char norm[M15_VFS_PATH_MAX];
    if (m15_vfs_normalize_path(path, norm, sizeof(norm)) != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (norm_out && norm_sz > 0)
        snprintf(norm_out, norm_sz, "%s", norm);

    bool in_sub = false;
    enum m15_vfs_path_kind kind = m15_vfs_classify_path(norm, NULL, NULL, &in_sub);
    if (!vfs->rw_enabled || kind != M15_VFS_RW_DIR) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    /* Both allowed RW dirs already exist inside volatile_dir */
    vfs->last_err_class = M15_ERR_OS_ERR;
    return EEXIST;
}

int m15_vfs_rmdir(struct m15_vfs *vfs, const char *path,
                  char *norm_out, size_t norm_sz)
{
    if (!vfs || !path)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;

    char norm[M15_VFS_PATH_MAX];
    if (m15_vfs_normalize_path(path, norm, sizeof(norm)) != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (norm_out && norm_sz > 0)
        snprintf(norm_out, norm_sz, "%s", norm);

    /* Never allow removing root/registry directories themselves */
    vfs->last_err_class = M15_ERR_SANDBOX_DENY;
    vfs->stats.denials_total++;
    return M15_AEE_EACCES;
}

int m15_vfs_opendir(struct m15_vfs *vfs, const char *path, uint64_t *dir_out,
                    char *norm_out, size_t norm_sz)
{
    if (!vfs || !path || !dir_out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;

    char norm[M15_VFS_PATH_MAX];
    if (m15_vfs_normalize_path(path, norm, sizeof(norm)) != 0) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }
    if (norm_out && norm_sz > 0)
        snprintf(norm_out, norm_sz, "%s", norm);

    bool in_sub = false;
    enum m15_vfs_path_kind kind = m15_vfs_classify_path(norm, NULL, NULL, &in_sub);
    int base_fd = -1;
    if (kind == M15_VFS_RO_DIR) {
        base_fd = vfs->ro_cfg_dirfd;
    } else if (kind == M15_VFS_RW_DIR) {
        if (!vfs->rw_enabled) {
            vfs->last_err_class = M15_ERR_SANDBOX_DENY;
            vfs->stats.denials_total++;
            return M15_AEE_EACCES;
        }
        base_fd = in_sub ? vfs->vol_reg_dirfd : vfs->vol_dirfd;
    } else {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_EACCES;
    }

    size_t idx = M15_VFS_MAX_OPEN_DIRS;
    for (size_t i = 0; i < M15_VFS_MAX_OPEN_DIRS; i++) {
        if (!vfs->dirs[i].in_use) {
            idx = i;
            break;
        }
    }
    if (idx == M15_VFS_MAX_OPEN_DIRS) {
        vfs->last_err_class = M15_ERR_SANDBOX_DENY;
        vfs->stats.denials_total++;
        return M15_AEE_ENOMEMORY;
    }

    int dfd = openat(base_fd, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) {
        vfs->last_err_class = M15_ERR_OS_ERR;
        return errno;
    }
    DIR *dp = fdopendir(dfd);
    if (!dp) {
        int e = errno;
        close(dfd);
        vfs->last_err_class = M15_ERR_OS_ERR;
        return e;
    }

    vfs->dirs[idx].in_use = true;
    vfs->dirs[idx].dp = dp;
    vfs->dirs[idx].base_dirfd = base_fd;
    *dir_out = M15_DIR_HANDLE_BASE + (uint64_t)idx;
    vfs->stats.dirs_opened++;
    return 0;
}

static struct m15_vfs_dir_slot *get_dir_slot(struct m15_vfs *vfs, uint64_t h)
{
    if (!vfs || !vfs->dirs || h < M15_DIR_HANDLE_BASE)
        return NULL;
    uint64_t idx = h - M15_DIR_HANDLE_BASE;
    if (idx >= M15_VFS_MAX_OPEN_DIRS)
        return NULL;
    return vfs->dirs[idx].in_use ? &vfs->dirs[idx] : NULL;
}

int m15_vfs_closedir(struct m15_vfs *vfs, uint64_t dir_handle)
{
    if (!vfs)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_dir_slot *slot = get_dir_slot(vfs, dir_handle);
    if (!slot)
        return M15_AEE_EINVAL;
    closedir(slot->dp);
    memset(slot, 0, sizeof(*slot));
    return 0;
}

int m15_vfs_readdir(struct m15_vfs *vfs, uint64_t dir_handle,
                    struct m15_apps_std_dirent_wire *out)
{
    if (!vfs || !out)
        return M15_AEE_EBADPARM;
    vfs->last_err_class = M15_ERR_NONE;
    vfs->stats.ops_total++;
    struct m15_vfs_dir_slot *slot = get_dir_slot(vfs, dir_handle);
    if (!slot)
        return M15_AEE_EINVAL;

    memset(out, 0, sizeof(*out));
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(slot->dp);
        if (!ent) {
            if (errno != 0)
                return errno;
            out->beof = 1;
            return 0;
        }
        /* Skip symlinks to preserve sandbox boundary */
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            struct stat st;
            if (fstatat(slot->base_dirfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
                continue;
            if (S_ISLNK(st.st_mode))
                continue;
        }
        out->ino = (int32_t)ent->d_ino;
        snprintf(out->name, sizeof(out->name), "%s", ent->d_name);
        out->beof = 0;
        return 0;
    }
}

/* Confined dirfd inspection for Outcome 4 (never opens or reads file content) */
int m15_vfs_inspect_final_state(const struct m15_vfs *vfs,
                                struct m15_vfs_final_state *out)
{
    if (!vfs || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    out->key_groups_total = 8U;

    if (!vfs->rw_enabled || vfs->vol_dirfd < 0 || vfs->vol_reg_dirfd < 0)
        return -EINVAL;

    struct stat st;
    if (fstatat(vfs->vol_dirfd, "sns_reg_version", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISREG(st.st_mode)) {
        out->version_present = true;
        out->version_size = (st.st_size > 0) ? (uint64_t)st.st_size : 0;
    }

    if (fstatat(vfs->vol_dirfd, "temp.json", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISREG(st.st_mode)) {
        out->temp_present = true;
        out->temp_size = (st.st_size > 0) ? (uint64_t)st.st_size : 0;
    }

    int dfd = openat(vfs->vol_reg_dirfd, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0)
        return -errno;
    DIR *dp = fdopendir(dfd);
    if (!dp) {
        int e = errno;
        close(dfd);
        return -e;
    }

    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dp);
        if (!ent)
            break;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (fstatat(vfs->vol_reg_dirfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        if (S_ISLNK(st.st_mode)) {
            out->final_symlink_skipped++;
            continue;
        }
        if (!S_ISREG(st.st_mode))
            continue;

        if (st.st_size > 0) {
            out->final_nonempty_group_files++;
            out->final_group_bytes_total += (uint64_t)st.st_size;

            if (strcmp(ent->d_name, "bma4_0_platform.config") == 0)
                out->has_bma4_platform_cfg = true;
            else if (strcmp(ent->d_name, "bma4_0.accel.config") == 0)
                out->has_bma4_accel_cfg = true;
            else if (strcmp(ent->d_name, "lis2hh12_0_platform.config") == 0)
                out->has_lis2hh12_platform_cfg = true;
            else if (strcmp(ent->d_name, "bu27030_0_platform.config") == 0)
                out->has_bu27030_platform_cfg = true;
            else if (strcmp(ent->d_name, "qmc630x_0_platform.config") == 0)
                out->has_qmc630x_platform_cfg = true;
            else if (strcmp(ent->d_name, "mmc56x3x_0_platform.config") == 0)
                out->has_mmc56x3x_platform_cfg = true;
            else if (strcmp(ent->d_name, "default_sensors.accel") == 0)
                out->has_default_accel = true;
            else if (strcmp(ent->d_name, "sensors_registry") == 0)
                out->has_sensors_registry = true;
        } else {
            out->final_empty_group_files++;
        }
    }
    closedir(dp);

    out->key_groups_present =
        (uint32_t)out->has_bma4_platform_cfg +
        (uint32_t)out->has_bma4_accel_cfg +
        (uint32_t)out->has_lis2hh12_platform_cfg +
        (uint32_t)out->has_bu27030_platform_cfg +
        (uint32_t)out->has_qmc630x_platform_cfg +
        (uint32_t)out->has_mmc56x3x_platform_cfg +
        (uint32_t)out->has_default_accel +
        (uint32_t)out->has_sensors_registry;

    /*
     * Strict Outcome 4 rule:
     *   - Only PASS if actual non-empty final regular group files exist in registry/.
     *   - Version file alone, residual temp.json, empty files, or deleted writes -> FAIL.
     */
    out->outcome4_groups_pass = (out->final_nonempty_group_files > 0);

    if (out->has_bma4_platform_cfg && out->has_bma4_accel_cfg &&
        out->key_groups_present >= 3U) {
        out->key_groups_status = 2; /* PASS */
    } else if (out->key_groups_present > 0) {
        out->key_groups_status = 1; /* PARTIAL */
    } else {
        out->key_groups_status = 0; /* NONE */
    }

    out->inspected_ok = true;
    return 0;
}

/* Helper for offline dry-run verification: read small RO text file via VFS */
static int vfs_read_small_text(struct m15_vfs *vfs, const char *vpath,
                               char *buf, size_t cap, size_t *len_out)
{
    uint32_t h = 0;
    int rc = m15_vfs_fopen(vfs, vpath, "rb", &h, NULL, 0);
    if (rc != 0)
        return rc;
    size_t total = 0;
    while (total + 1 < cap) {
        uint32_t n = 0, beof = 0;
        rc = m15_vfs_fread(vfs, h, (uint8_t *)(buf + total),
                           (uint32_t)(cap - 1 - total), &n, &beof);
        if (rc != 0) {
            m15_vfs_fclose(vfs, h);
            return rc;
        }
        total += n;
        if (beof || n == 0)
            break;
    }
    buf[total] = '\0';
    m15_vfs_fclose(vfs, h);
    if (len_out)
        *len_out = total;
    return 0;
}

static bool json_has_token(const char *json, const char *needle)
{
    return json && needle && strstr(json, needle) != NULL;
}

int m15_vfs_dry_run_check(struct m15_vfs *vfs,
                          struct m15_dry_run_report *rep,
                          char *errbuf,
                          size_t errbuf_len)
{
    if (!vfs || !rep)
        return -EINVAL;
    memset(rep, 0, sizeof(*rep));
    rep->virt_identity_total = (uint32_t)M15_VIRT_FILE_COUNT;

    /* 1. Read & validate /vendor/etc/sensors/sns_reg_config via VFS */
    char cfg_buf[4096];
    size_t cfg_len = 0;
    if (vfs_read_small_text(vfs, "/vendor/etc/sensors/sns_reg_config",
                            cfg_buf, sizeof(cfg_buf), &cfg_len) != 0 || cfg_len == 0) {
        set_err(errbuf, errbuf_len, "failed to read /vendor/etc/sensors/sns_reg_config via VFS");
        return -ENOENT;
    }
    rep->sns_reg_config_ok = true;

    char *saveptr = NULL;
    for (char *line = strtok_r(cfg_buf, "\r\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\r\n", &saveptr)) {
        if (strncmp(line, "file=", 5) == 0) {
            char *eq = strchr(line + 5, '=');
            if (!eq)
                continue;
            *eq = '\0';
            const char *key = line + 5;
            const char *fpath = eq + 1;
            if (strcmp(key, "output") == 0) {
                char norm[M15_VFS_PATH_MAX];
                if (m15_vfs_normalize_path(fpath, norm, sizeof(norm)) == 0 &&
                    m15_vfs_classify_path(norm, NULL, NULL, NULL) == M15_VFS_RW_DIR) {
                    rep->output_path_ok = true;
                }
            } else {
                char vbuf[64];
                size_t vlen = 0;
                if (vfs_read_small_text(vfs, fpath, vbuf, sizeof(vbuf), &vlen) == 0 && vlen > 0)
                    rep->virt_identity_ok++;
            }
        } else if (strncmp(line, "property=", 9) == 0) {
            rep->props_found++;
        }
    }

    /* 2. Enumerate JSON files in /vendor/etc/sensors/config via VFS opendir/readdir */
    uint64_t dh = 0;
    if (m15_vfs_opendir(vfs, "/vendor/etc/sensors/config", &dh, NULL, 0) != 0) {
        set_err(errbuf, errbuf_len, "failed to opendir /vendor/etc/sensors/config via VFS");
        return -ENOENT;
    }
    for (;;) {
        struct m15_apps_std_dirent_wire ent;
        if (m15_vfs_readdir(vfs, dh, &ent) != 0) {
            m15_vfs_closedir(vfs, dh);
            set_err(errbuf, errbuf_len, "readdir failed on /vendor/etc/sensors/config");
            return -EIO;
        }
        if (ent.beof)
            break;
        size_t nlen = strlen(ent.name);
        if (nlen > 5 && strcmp(ent.name + nlen - 5, ".json") == 0)
            rep->config_json_count++;
    }
    m15_vfs_closedir(vfs, dh);

    /* 3. Verify key Redmi 12 5G (sky) JSON filter alignment against R1 virtual identity */
    char jbuf[16384];
    if (vfs_read_small_text(vfs, "/vendor/etc/sensors/config/sky_bma4xy_first_0.json",
                            jbuf, sizeof(jbuf), NULL) == 0) {
        rep->sky_bma4_matched = json_has_token(jbuf, "\"QRD\"") &&
                                json_has_token(jbuf, "\"568\"");
    }
    if (vfs_read_small_text(vfs, "/vendor/etc/sensors/config/sky_bu27030_0.json",
                            jbuf, sizeof(jbuf), NULL) == 0) {
        rep->sky_bu27030_matched = json_has_token(jbuf, "\"QRD\"") &&
                                   json_has_token(jbuf, "\"568\"");
    }
    if (vfs_read_small_text(vfs, "/vendor/etc/sensors/config/sky_qmc630x_0_WITH-NFC.json",
                            jbuf, sizeof(jbuf), NULL) == 0) {
        rep->sky_qmc_with_nfc_matched = json_has_token(jbuf, "\"QRD\"") &&
                                        json_has_token(jbuf, "\"568\"") &&
                                        json_has_token(jbuf, "\"S88029JA1\"");
    }
    if (vfs_read_small_text(vfs, "/vendor/etc/sensors/config/sky_qmc630x_0__NO-NFC.json",
                            jbuf, sizeof(jbuf), NULL) == 0) {
        rep->sky_qmc_no_nfc_mismatched = !json_has_token(jbuf, "\"S88029JA1\"");
    }

    if (!rep->sns_reg_config_ok || !rep->output_path_ok ||
        rep->virt_identity_ok != rep->virt_identity_total ||
        rep->config_json_count == 0) {
        set_err(errbuf, errbuf_len, "dry-run check failed: incomplete config or identity mapping");
        return -EINVAL;
    }

    return 0;
}
