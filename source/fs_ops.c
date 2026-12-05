#include "fs_ops.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef __lv2ppu__
#include <sys/file.h>
static inline s32 ps3_lv2_link(const char *oldp, const char *newp) {
    lv2syscall2(810, (u64)oldp, (u64)newp);
    return_to_user_prog(s32);
}
#endif

#ifdef USE_NTFS
#include "ntfs.h"
static ntfs_md *g_ntfs_mounts = NULL;
static int      g_ntfs_count  = 0;
#endif

int calc_percent_u64(uint64_t copied, uint64_t total) {
    if (total == 0) return 100;
    if (copied >= total) return 100;
    double pct = ((double)copied * 100.0) / (double)total;
    int ipct = (int)pct;
    if (ipct < 0) ipct = 0;
    if (ipct > 100) ipct = 100;
    return ipct;
}

void format_bytes_str(uint64_t bytes, char *out, size_t out_len) {
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double val = (double)bytes;
    int u = 0;
    while (val >= 1024.0 && u < 4) { val /= 1024.0; u++; }
    if (u == 0) snprintf(out, out_len, "%llu B", (unsigned long long)bytes);
    else        snprintf(out, out_len, "%.2f %s", val, units[u]);
}

void format_eta_str(uint32_t seconds, char *out, size_t out_len) {
    if (seconds == 0 || seconds > 86400 * 7) { snprintf(out, out_len, "--:--"); return; }
    uint32_t h = seconds / 3600, m = (seconds % 3600) / 60, s = seconds % 60;
    if (h > 0) snprintf(out, out_len, "%uh %02um %02us", h, m, s);
    else       snprintf(out, out_len, "%um %02us left", m, s);
}

void format_duration_str(uint32_t seconds, char *out, size_t out_len) {
    uint32_t h = seconds / 3600, m = (seconds % 3600) / 60, s = seconds % 60;
    if (h > 0)      snprintf(out, out_len, "%uj %02um %02ud", h, m, s);
    else if (m > 0) snprintf(out, out_len, "%um %02ud", m, s);
    else            snprintf(out, out_len, "%ud", s);
}

/* Mengembalikan:
 * 3 = *.66600 (format standar PS3Splitter / OpenSplit / multiMAN di FAT32)
 * 2 = *.00 (2 digit)
 * 1 = *.0  (1 digit)
 * 0 = bukan split file pertama
 */
int is_split_iso_first(const char *path, char *base_out, size_t out_len) {
    if (!path) return 0;
    size_t len = strlen(path);
    if (len > 6 && strcmp(path + len - 6, ".66600") == 0) {
        if (base_out && out_len > 0) {
            size_t n = len - 6; if (n >= out_len) n = out_len - 1;
            memcpy(base_out, path, n); base_out[n] = '\0';
        }
        return 3;
    }
    if (len > 3 && strcmp(path + len - 3, ".00") == 0) {
        if (base_out && out_len > 0) {
            size_t n = len - 3; if (n >= out_len) n = out_len - 1;
            memcpy(base_out, path, n); base_out[n] = '\0';
        }
        return 2;
    }
    if (len > 2 && strcmp(path + len - 2, ".0") == 0) {
        if (base_out && out_len > 0) {
            size_t n = len - 2; if (n >= out_len) n = out_len - 1;
            memcpy(base_out, path, n); base_out[n] = '\0';
        }
        return 1;
    }
    return 0;
}

int is_split_iso_cont(const char *path) {
    if (!path) return 0;
    const char *dot = strrchr(path, '.');
    if (!dot || dot == path || dot[1] == '\0') return 0;
    const char *ext = dot + 1;
    size_t elen = strlen(ext);
    if (elen == 5 && strncmp(ext, "666", 3) == 0 &&
        isdigit((unsigned char)ext[3]) && isdigit((unsigned char)ext[4])) {
        return (atoi(ext + 3) > 0) ? 1 : 0;
    }
    if (elen >= 1 && elen <= 2) {
        for (size_t i = 0; i < elen; i++) {
            if (!isdigit((unsigned char)ext[i])) return 0;
        }
        return (atoi(ext) > 0) ? 1 : 0;
    }
    return 0;
}

static int is_split_cont_with_first(const char *path) {
    if (!is_split_iso_cont(path)) return 0;
    const char *dot = strrchr(path, '.');
    if (!dot) return 0;
    size_t base_len = (size_t)(dot - path);
    if (base_len >= MAX_PATH_LEN - 8) return 0;
    char first_path[MAX_PATH_LEN];
    memcpy(first_path, path, base_len);
    const char *ext = dot + 1;
    size_t elen = strlen(ext);
    if (elen == 5 && strncmp(ext, "666", 3) == 0) {
        strcpy(first_path + base_len, ".66600");
    } else if (elen == 2) {
        strcpy(first_path + base_len, ".00");
    } else {
        strcpy(first_path + base_len, ".0");
    }
    return fs_path_exists(first_path);
}

int extract_ps3_title_id(const char *filename, char out_id[10]) {
    if (!filename) return 0;
    size_t len = strlen(filename);
    if (len < 9) return 0;
    const char *prefixes[] = {"BLES","BLUS","BCES","BCUS","BLJM","BCJS","BLAS","BCAS","NPEB","NPUB","NPJB","NPEA","NPUA"};
    int np = (int)(sizeof(prefixes) / sizeof(prefixes[0]));

    for (size_t i = 0; i + 9 <= len; i++) {
        for (int p = 0; p < np; p++) {
            if (strncasecmp(filename + i, prefixes[p], 4) == 0) {
                int ok = 1;
                for (int d = 4; d < 9; d++) if (!isdigit((unsigned char)filename[i + d])) { ok = 0; break; }
                if (ok) {
                    for (int k = 0; k < 4; k++) out_id[k] = (char)toupper((unsigned char)filename[i + k]);
                    for (int k = 4; k < 9; k++) out_id[k] = filename[i + k];
                    out_id[9] = '\0';
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void normalize_pkg_base(const char *name, char *out, size_t out_len) {
    size_t j = 0;
    for (size_t i = 0; name[i] && j + 1 < out_len; i++) {
        if (strncasecmp(name + i, "part", 4) == 0) break;
        if (strncasecmp(name + i, ".pkg", 4) == 0) break;
        char c = (char)tolower((unsigned char)name[i]);
        if (isalnum((unsigned char)c)) out[j++] = c;
    }
    out[j] = '\0';
}

int pkg_is_same_series(const char *name_a, const char *name_b) {
    if (!name_a || !name_b) return 0;
    size_t la = strlen(name_a), lb = strlen(name_b);
    if (la < 4 || lb < 4) return 0;
    if (strcasecmp(name_a + la - 4, ".pkg") != 0 || strcasecmp(name_b + lb - 4, ".pkg") != 0) return 0;
    char ba[128], bb[128];
    normalize_pkg_base(name_a, ba, sizeof(ba));
    normalize_pkg_base(name_b, bb, sizeof(bb));
    if (strlen(ba) < 4 || strlen(bb) < 4) return 0;
    return (strcmp(ba, bb) == 0) ? 1 : 0;
}

static double get_time_sec(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + ((double)tv.tv_usec / 1e6);
}

int fs_ntfs_mount_all(void) {
#ifdef USE_NTFS
    fs_ntfs_unmount_all();
    g_ntfs_count = ntfsMountAll(&g_ntfs_mounts, NTFS_DEFAULT | NTFS_RECOVER);
    if (g_ntfs_count < 0) g_ntfs_count = 0;
    return g_ntfs_count;
#else
    return 0;
#endif
}

void fs_ntfs_unmount_all(void) {
#ifdef USE_NTFS
    if (g_ntfs_mounts) {
        for (int i = 0; i < g_ntfs_count; i++) ntfsUnmount(g_ntfs_mounts[i].name, 1);
        free(g_ntfs_mounts);
        g_ntfs_mounts = NULL;
    }
    g_ntfs_count = 0;
#endif
}

int fs_get_ntfs_count(void) {
#ifdef USE_NTFS
    return g_ntfs_count;
#else
    return 0;
#endif
}

const char *fs_get_ntfs_name(int index) {
#ifdef USE_NTFS
    if (index >= 0 && index < g_ntfs_count && g_ntfs_mounts) return g_ntfs_mounts[index].name;
#else
    (void)index;
#endif
    return NULL;
}

#ifdef USE_NTFS
static int is_ntfs_path(const char *path) {
    if (!path) return 0;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    return (strncmp(p, "ntfs", 4) == 0 || strncmp(p, "ext", 3) == 0);
}

static const char *ntfs_norm(const char *path, char *buf, size_t len) {
    const char *p = (path[0] == '/') ? (path + 1) : path;
    size_t plen = strlen(p);
    if (plen > 0 && p[plen - 1] == ':') snprintf(buf, len, "%s/", p);
    else                                snprintf(buf, len, "%s", p);
    return buf;
}
#endif

static void join_path(const char *base, const char *name, char *out, size_t out_len) {
    size_t blen = strlen(base);
    if (blen > 0 && base[blen - 1] == '/') snprintf(out, out_len, "%s%s", base, name);
    else                                   snprintf(out, out_len, "%s/%s", base, name);
}

static int fs_stat_size(const char *path, uint64_t *size_out, int *is_dir_out) {
#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        struct stat st;
        if (ps3ntfs_stat(npath, &st) != 0) return -1;
        if (size_out)   *size_out   = (uint64_t)st.st_size;
        if (is_dir_out) *is_dir_out = S_ISDIR(st.st_mode) ? 1 : 0;
        return 0;
    }
#endif
#ifdef __lv2ppu__
    sysFSStat st;
    if (sysLv2FsStat(path, &st) != 0) return -1;
    if (size_out)   *size_out   = (uint64_t)st.st_size;
    if (is_dir_out) *is_dir_out = S_ISDIR(st.st_mode) ? 1 : 0;
    return 0;
#else
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (size_out)   *size_out   = (uint64_t)st.st_size;
    if (is_dir_out) *is_dir_out = S_ISDIR(st.st_mode) ? 1 : 0;
    return 0;
#endif
}

int fs_path_exists(const char *path) {
    return (fs_stat_size(path, NULL, NULL) == 0) ? 1 : 0;
}

static int entry_cmp(const void *a, const void *b) {
    const FileEntry *ea = (const FileEntry *)a;
    const FileEntry *eb = (const FileEntry *)b;
    if (ea->is_dir != eb->is_dir) return eb->is_dir - ea->is_dir;
    return strcasecmp(ea->name, eb->name);
}

int fs_list_dir(const char *path, FileEntry *entries, int max_entries) {
    int count = 0;

#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        DIR_ITER *pdir = ps3ntfs_diropen(npath);
        if (!pdir) return 0;

        char fname[256];
        struct stat st;
        while (count < max_entries && ps3ntfs_dirnext(pdir, fname, &st) == 0) {
            if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
            memset(&entries[count], 0, sizeof(FileEntry));
            strncpy(entries[count].name, fname, sizeof(entries[count].name) - 1);
            entries[count].is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
            entries[count].size   = (uint64_t)st.st_size;
            count++;
        }
        ps3ntfs_dirclose(pdir);
        if (count > 1) qsort(entries, (size_t)count, sizeof(FileEntry), entry_cmp);
        return count;
    }
#endif

#ifdef __lv2ppu__
    s32 dfd = -1;
    if (sysLv2FsOpenDir(path, &dfd) != 0) return 0;
    sysFSDirent dent;
    u64 nread = 0;
    while (count < max_entries && sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        memset(&entries[count], 0, sizeof(FileEntry));
        strncpy(entries[count].name, dent.d_name, sizeof(entries[count].name) - 1);
        char full[MAX_PATH_LEN];
        join_path(path, dent.d_name, full, sizeof(full));
        fs_stat_size(full, &entries[count].size, &entries[count].is_dir);
        count++;
    }
    sysLv2FsCloseDir(dfd);
#else
    DIR *dir = opendir(path);
    if (!dir) return 0;
    struct dirent *dent = NULL;
    while (count < max_entries && (dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        memset(&entries[count], 0, sizeof(FileEntry));
        strncpy(entries[count].name, dent->d_name, sizeof(entries[count].name) - 1);
        char full[MAX_PATH_LEN];
        join_path(path, dent->d_name, full, sizeof(full));
        fs_stat_size(full, &entries[count].size, &entries[count].is_dir);
        count++;
    }
    closedir(dir);
#endif
    if (count > 1) qsort(entries, (size_t)count, sizeof(FileEntry), entry_cmp);
    return count;
}

int fs_mkdir_p(const char *path) {
    char tmp[MAX_PATH_LEN];
#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        ntfs_norm(path, tmp, sizeof(tmp));
        char *colon = strchr(tmp, ':');
        char *start = colon ? (colon + 2) : (tmp + 1);
        for (char *p = start; *p; p++) {
            if (*p == '/') { *p = '\0'; ps3ntfs_mkdir(tmp, 0777); *p = '/'; }
        }
        ps3ntfs_mkdir(tmp, 0777);
        return 0;
    }
#endif
    strncpy(tmp, path, sizeof(tmp) - 1); tmp[sizeof(tmp) - 1] = '\0';
    size_t len = strlen(tmp);
    if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
#ifdef __lv2ppu__
            sysLv2FsMkdir(tmp, 0777);
#else
            mkdir(tmp, 0777);
#endif
            *p = '/';
        }
    }
#ifdef __lv2ppu__
    sysLv2FsMkdir(tmp, 0777);
#else
    mkdir(tmp, 0777);
#endif
    return 0;
}

int fs_delete_recursive_cb(const char *path, int *done_cnt, int total_est,
                           DeleteProgressCallback on_del, void *userdata) {
    const char *sl = strrchr(path, '/');
    const char *base = sl ? (sl + 1) : path;
    if (on_del) on_del(done_cnt ? (*done_cnt + 1) : 1, total_est, base, userdata);

#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        struct stat st;
        if (ps3ntfs_stat(npath, &st) != 0) return -1;
        if (!S_ISDIR(st.st_mode)) { int r = ps3ntfs_unlink(npath); if (done_cnt) (*done_cnt)++; return r; }
        DIR_ITER *pdir = ps3ntfs_diropen(npath);
        if (!pdir) return -1;
        char fname[256]; struct stat cst;
        while (ps3ntfs_dirnext(pdir, fname, &cst) == 0) {
            if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
            char child[MAX_PATH_LEN]; join_path(npath, fname, child, sizeof(child));
            fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
        }
        ps3ntfs_dirclose(pdir);
        int r = ps3ntfs_unlink(npath); if (done_cnt) (*done_cnt)++; return r;
    }
#endif

#ifdef __lv2ppu__
    sysFSStat st;
    if (sysLv2FsStat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) { int r = sysLv2FsUnlink(path); if (done_cnt) (*done_cnt)++; return r; }
    s32 dfd = -1;
    if (sysLv2FsOpenDir(path, &dfd) != 0) return -1;
    sysFSDirent dent; u64 nread = 0;
    while (sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN]; join_path(path, dent.d_name, child, sizeof(child));
        fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
    }
    sysLv2FsCloseDir(dfd);
    int r = sysLv2FsRmdir(path); if (done_cnt) (*done_cnt)++; return r;
#else
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) { int r = unlink(path); if (done_cnt) (*done_cnt)++; return r; }
    DIR *dir = opendir(path);
    if (!dir) return -1;
    struct dirent *dent = NULL;
    while ((dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN]; join_path(path, dent->d_name, child, sizeof(child));
        fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
    }
    closedir(dir);
    int r = rmdir(path); if (done_cnt) (*done_cnt)++; return r;
#endif
}

int fs_delete_recursive(const char *path) {
    return fs_delete_recursive_cb(path, NULL, 1, NULL, NULL);
}

int fs_collect_copy_tasks(const char *src_path, const char *dst_path,
                          CopyTask *tasks, int *task_count, int max_tasks,
                          uint64_t *total_bytes_out) {
    uint64_t fsz = 0;
    int is_dir = 0;
    if (fs_stat_size(src_path, &fsz, &is_dir) != 0) return -1;

    if (!is_dir) {
        if (*task_count >= max_tasks) return -2;

        /*
         * AUTO-MERGE SPLIT ISO (.iso.0, .iso.1, .iso.2, ... -> 1 file .iso utuh!)
         * Berlaku otomatis saat menyalin file .iso.0 ke /dev_hdd0 (internal PS3)
         */
        char src_base[MAX_PATH_LEN], dst_base[MAX_PATH_LEN];
        int dst_is_hdd = (strncmp(dst_path, "/dev_hdd0", 9) == 0);
#ifndef __lv2ppu__
        /* Izinkan tes host untuk memverifikasi auto-merge juga */
        dst_is_hdd = 1;
#endif
        int split_fmt = is_split_iso_first(src_path, src_base, sizeof(src_base));
        if (dst_is_hdd && split_fmt > 0 && is_split_iso_first(dst_path, dst_base, sizeof(dst_base)) > 0) {
            uint64_t merged_sz = fsz;
            int parts = 1;
            for (int p = 1; p < MAX_SPLIT_PARTS; p++) {
                char part_path[MAX_PATH_LEN];
                if (split_fmt == 3)      snprintf(part_path, sizeof(part_path), "%s.666%02d", src_base, p);
                else if (split_fmt == 2) snprintf(part_path, sizeof(part_path), "%s.%02d", src_base, p);
                else                     snprintf(part_path, sizeof(part_path), "%s.%d", src_base, p);
                uint64_t psz = 0; int pdir = 0;
                if (fs_stat_size(part_path, &psz, &pdir) == 0 && !pdir) {
                    merged_sz += psz;
                    parts++;
                } else {
                    break;
                }
            }
            if (parts >= 2) {
                /* Tambahkan .iso HANYA untuk file di folder PS3ISO atau jika file hasil gabungan
                 * memang belum punya ekstensi asli (jangan tambahkan .iso pada file .psarc/.rpf/.cpk di hdd0/game!) */
                const char *fn_only = strrchr(dst_base, '/');
                fn_only = fn_only ? (fn_only + 1) : dst_base;
                const char *ext_dot = strrchr(fn_only, '.');
                int is_ps3iso_dir = (strstr(dst_path, "/PS3ISO/") != NULL);
                int has_known_ext = (ext_dot && strlen(ext_dot) >= 2 && strlen(ext_dot) <= 6);
                size_t dlen = strlen(dst_base);
                if ((is_ps3iso_dir || (split_fmt != 3 && !has_known_ext)) &&
                    (dlen < 4 || strcasecmp(dst_base + dlen - 4, ".iso") != 0)) {
                    strncat(dst_base, ".iso", sizeof(dst_base) - dlen - 1);
                }
                CopyTask *t = &tasks[*task_count];
                strncpy(t->src_path, src_base, MAX_PATH_LEN - 1); t->src_path[MAX_PATH_LEN - 1] = '\0';
                strncpy(t->dst_path, dst_base, MAX_PATH_LEN - 1); t->dst_path[MAX_PATH_LEN - 1] = '\0';
                t->file_size   = merged_sz;
                t->split_parts = (split_fmt << 16) | parts; /* format di high-word, jumlah part di low-word */
                *total_bytes_out += merged_sz;
                (*task_count)++;
                return 0;
            }
        }

        CopyTask *t = &tasks[*task_count];
        strncpy(t->src_path, src_path, MAX_PATH_LEN - 1); t->src_path[MAX_PATH_LEN - 1] = '\0';
        strncpy(t->dst_path, dst_path, MAX_PATH_LEN - 1); t->dst_path[MAX_PATH_LEN - 1] = '\0';
        t->file_size   = fsz;
        t->split_parts = 0;
        *total_bytes_out += fsz;
        (*task_count)++;
        return 0;
    }

    fs_mkdir_p(dst_path);

#ifdef USE_NTFS
    if (is_ntfs_path(src_path)) {
        char nsrc[MAX_PATH_LEN]; ntfs_norm(src_path, nsrc, sizeof(nsrc));
        DIR_ITER *pdir = ps3ntfs_diropen(nsrc);
        if (!pdir) return -1;
        char fname[256]; struct stat cst;
        while (ps3ntfs_dirnext(pdir, fname, &cst) == 0) {
            if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
            char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
            join_path(src_path, fname, next_src, sizeof(next_src));
            join_path(dst_path, fname, next_dst, sizeof(next_dst));
            if (is_split_cont_with_first(next_src)) continue; /* Sudah digabung lewat .iso.0 */
            fs_collect_copy_tasks(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
        }
        ps3ntfs_dirclose(pdir);
        return 0;
    }
#endif

#ifdef __lv2ppu__
    s32 dfd = -1;
    if (sysLv2FsOpenDir(src_path, &dfd) != 0) return -1;
    sysFSDirent dent; u64 nread = 0;
    while (sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
        join_path(src_path, dent.d_name, next_src, sizeof(next_src));
        join_path(dst_path, dent.d_name, next_dst, sizeof(next_dst));
        if (is_split_cont_with_first(next_src)) continue;
        fs_collect_copy_tasks(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
    }
    sysLv2FsCloseDir(dfd);
#else
    DIR *dir = opendir(src_path);
    if (!dir) return -1;
    struct dirent *dent = NULL;
    while ((dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
        join_path(src_path, dent->d_name, next_src, sizeof(next_src));
        join_path(dst_path, dent->d_name, next_dst, sizeof(next_dst));
        if (is_split_cont_with_first(next_src)) continue;
        fs_collect_copy_tasks(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
    }
    closedir(dir);
#endif
    return 0;
}

typedef struct { int use_ntfs; int fd; } DirectFile;

static int df_open_read(DirectFile *df, const char *path) {
    df->use_ntfs = 0; df->fd = -1;
#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        df->use_ntfs = 1;
        df->fd = ps3ntfs_open(npath, O_RDONLY, 0);
        return (df->fd >= 0) ? 0 : -1;
    }
#endif
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(path, SYS_O_RDONLY, &fd, 0, NULL, 0) != 0) return -1;
    df->fd = (int)fd;
    return 0;
#else
    df->fd = open(path, O_RDONLY);
    return (df->fd >= 0) ? 0 : -1;
#endif
}

static int df_open_write(DirectFile *df, const char *path) {
    df->use_ntfs = 0; df->fd = -1;
#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        df->use_ntfs = 1;
        df->fd = ps3ntfs_open(npath, O_WRONLY | O_CREAT | O_TRUNC, 0);
        return (df->fd >= 0) ? 0 : -1;
    }
#endif
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(path, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0777, NULL, 0) != 0) return -1;
    sysLv2FsChmod(path, 0777);
    df->fd = (int)fd;
    return 0;
#else
    df->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    return (df->fd >= 0) ? 0 : -1;
#endif
}

static ssize_t df_read(DirectFile *df, void *buf, size_t len) {
#ifdef USE_NTFS
    if (df->use_ntfs) return ps3ntfs_read(df->fd, buf, len);
#endif
#ifdef __lv2ppu__
    u64 nread = 0;
    if (sysLv2FsRead((s32)df->fd, buf, (u64)len, &nread) != 0) return -1;
    return (ssize_t)nread;
#else
    return read(df->fd, buf, len);
#endif
}

static int df_write_all(DirectFile *df, const uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = 0;
#ifdef USE_NTFS
        if (df->use_ntfs) n = ps3ntfs_write(df->fd, (const char *)(buf + done), len - done);
        else
#endif
        {
#ifdef __lv2ppu__
            u64 nw = 0;
            if (sysLv2FsWrite((s32)df->fd, buf + done, (u64)(len - done), &nw) != 0) return -1;
            n = (ssize_t)nw;
#else
            n = write(df->fd, buf + done, len - done);
#endif
        }
        if (n <= 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

static void df_close(DirectFile *df) {
    if (df->fd < 0) return;
#ifdef USE_NTFS
    if (df->use_ntfs) { ps3ntfs_close(df->fd); df->fd = -1; return; }
#endif
#ifdef __lv2ppu__
    sysLv2FsClose((s32)df->fd);
#else
    close(df->fd);
#endif
    df->fd = -1;
}

unsigned char *fs_read_small_file(const char *path, size_t max_bytes, size_t *out_len) {
    if (out_len) *out_len = 0;
    DirectFile df;
    if (df_open_read(&df, path) != 0) return NULL;
    unsigned char *buf = (unsigned char *)malloc(max_bytes);
    if (!buf) { df_close(&df); return NULL; }
    size_t total = 0;
    while (total < max_bytes) {
        ssize_t n = df_read(&df, buf + total, max_bytes - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    df_close(&df);
    if (total == 0) { free(buf); return NULL; }
    if (out_len) *out_len = total;
    return buf;
}

int fs_execute_copy_queue(const CopyTask *tasks, int task_count, uint64_t total_bytes,
                          ProgressCallback on_progress,
                          CancelCheckCallback check_cancel,
                          void *userdata,
                          CopySummary *summary_out,
                          char *err_out, size_t err_len) {
    if (err_out && err_len > 0) err_out[0] = '\0';
    if (summary_out) memset(summary_out, 0, sizeof(*summary_out));

    uint8_t *buf = (uint8_t *)memalign(64, COPY_BUF_SIZE);
    if (!buf) {
        if (err_out) snprintf(err_out, err_len, "Memori buffer tidak cukup");
        return -1;
    }

    CopyProgress prog;
    memset(&prog, 0, sizeof(prog));
    prog.total_files = task_count;
    prog.total_bytes = total_bytes;

    double batch_start = get_time_sec();
    double last_ui_time = 0.0;
    int result = 0;

    for (int i = 0; i < task_count; i++) {
        const CopyTask *task = &tasks[i];
        double file_start = get_time_sec();

        prog.current_index       = i + 1;
        prog.current_file_size   = task->file_size;
        prog.current_file_copied = 0;

        const char *slash = strrchr(task->dst_path, '/');
        const char *disp_name = slash ? (slash + 1) : task->dst_path;
        int split_fmt = (task->split_parts >> 16) & 0xFF;
        int abs_parts = task->split_parts & 0xFFFF;
        if (abs_parts >= 2) {
            snprintf(prog.current_name, sizeof(prog.current_name), "%.200s (Merge %d parts)", disp_name, abs_parts);
        } else {
            snprintf(prog.current_name, sizeof(prog.current_name), "%.250s", disp_name);
        }

        char dst_parent[MAX_PATH_LEN];
        strncpy(dst_parent, task->dst_path, sizeof(dst_parent) - 1);
        dst_parent[sizeof(dst_parent) - 1] = '\0';
        char *last_sl = strrchr(dst_parent, '/');
        if (last_sl && last_sl != dst_parent) { *last_sl = '\0'; fs_mkdir_p(dst_parent); }

        if (on_progress) on_progress(&prog, userdata);

        DirectFile f_out;
        if (df_open_write(&f_out, task->dst_path) != 0) {
            if (err_out) snprintf(err_out, err_len, "Gagal buat file tujuan di HDD (cek folder/ruang)");
            result = -3; break;
        }

        int num_parts = (abs_parts >= 2) ? abs_parts : 1;
        for (int p = 0; p < num_parts; p++) {
            char cur_src[MAX_PATH_LEN];
            if (abs_parts >= 2 && split_fmt == 3)      snprintf(cur_src, sizeof(cur_src), "%s.666%02d", task->src_path, p);
            else if (abs_parts >= 2 && split_fmt == 2) snprintf(cur_src, sizeof(cur_src), "%s.%02d", task->src_path, p);
            else if (abs_parts >= 2 && split_fmt == 1) snprintf(cur_src, sizeof(cur_src), "%s.%d", task->src_path, p);
            else                                       snprintf(cur_src, sizeof(cur_src), "%s", task->src_path);

            DirectFile f_in;
            if (df_open_read(&f_in, cur_src) != 0) {
                if (err_out) snprintf(err_out, err_len, "Gagal buka part %d: %.80s", p, disp_name);
                result = -2; break;
            }

            ssize_t nread = 0;
            while ((nread = df_read(&f_in, buf, COPY_BUF_SIZE)) > 0) {
                if (check_cancel && check_cancel(userdata)) { prog.cancelled = 1; result = 1; break; }
                if (df_write_all(&f_out, buf, (size_t)nread) != 0) {
                    if (err_out) snprintf(err_out, err_len, "Gagal menulis ke HDD (ruang penuh / I/O error)");
                    result = -4; break;
                }

                prog.current_file_copied += (uint64_t)nread;
                prog.total_copied        += (uint64_t)nread;

                double now = get_time_sec();
                /* Update UI tiap 0.60 detik agar tidak memotong kecepatan transfer maksimal USB/HDD */
                if ((now - last_ui_time) >= 0.60 || prog.current_file_copied >= prog.current_file_size) {
                    double elapsed = now - batch_start;
                    if (elapsed < 0.05) elapsed = 0.05;
                    double bps = (double)prog.total_copied / elapsed;
                    prog.speed_mbps = bps / (1024.0 * 1024.0);
                    if (bps > 1.0 && prog.total_bytes > prog.total_copied) {
                        prog.eta_seconds = (uint32_t)((double)(prog.total_bytes - prog.total_copied) / bps);
                    } else {
                        prog.eta_seconds = 0;
                    }
                    if (on_progress) on_progress(&prog, userdata);
                    last_ui_time = now;
                }
            }
            if (nread < 0 && result == 0) {
                if (err_out) snprintf(err_out, err_len, "Gagal baca USB/NTFS saat copy (cek kabel USB)");
                result = -5;
            }
            df_close(&f_in);
            if (result != 0) break;
        }

        df_close(&f_out);

        if (prog.cancelled || result != 0) {
            fs_delete_recursive(task->dst_path);
            break;
        }

        if (summary_out && summary_out->count < MAX_COPY_SUMMARY) {
            CopySummaryItem *si = &summary_out->items[summary_out->count++];
            snprintf(si->name, sizeof(si->name), "%.250s", disp_name);
            si->size_bytes   = task->file_size;
            si->elapsed_sec  = (uint32_t)(get_time_sec() - file_start + 0.5);
            si->merged_parts = abs_parts;
        }
    }

    if (result == 0) {
        double tot_el = get_time_sec() - batch_start;
        if (summary_out) {
            summary_out->total_bytes = total_bytes;
            summary_out->total_sec   = (uint32_t)(tot_el + 0.5);
            summary_out->avg_mbps    = (tot_el > 0.05) ? ((double)total_bytes / tot_el) / (1024.0 * 1024.0) : 0.0;
        }
        if (on_progress) on_progress(&prog, userdata);
    }

    free(buf);
    return result;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v);
}

static void put_be64(uint8_t *p, uint64_t v) {
    put_be32(p, (uint32_t)(v >> 32));
    put_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFULL));
}

static size_t pdb_append_u32(uint8_t *buf, size_t pos, uint32_t key, uint32_t val) {
    put_be32(buf + pos, key); put_be32(buf + pos + 4, 4); put_be32(buf + pos + 8, 4); put_be32(buf + pos + 12, val);
    return pos + 16;
}

static size_t pdb_append_u64(uint8_t *buf, size_t pos, uint32_t key, uint64_t val) {
    put_be32(buf + pos, key); put_be32(buf + pos + 4, 8); put_be32(buf + pos + 8, 8); put_be64(buf + pos + 12, val);
    return pos + 20;
}

static size_t pdb_append_str(uint8_t *buf, size_t pos, uint32_t key, const char *str) {
    uint32_t slen = (uint32_t)strlen(str) + 1;
    put_be32(buf + pos, key); put_be32(buf + pos + 4, slen); put_be32(buf + pos + 8, slen);
    memcpy(buf + pos + 12, str, slen);
    return pos + 12 + slen;
}

static int write_raw_file(const char *path, const uint8_t *data, size_t len) {
    DirectFile df;
    if (df_open_write(&df, path) != 0) return -1;
    int rc = (len > 0) ? df_write_all(&df, data, len) : 0;
    df_close(&df);
    return rc;
}

int fs_queue_pkg_for_xmb(const char *pkg_path, const char *pkg_name,
                         ProgressCallback on_progress,
                         CancelCheckCallback check_cancel,
                         void *userdata,
                         char *err_out, size_t err_len) {
    size_t hlen = 0;
    unsigned char *hdr = fs_read_small_file(pkg_path, 128, &hlen);
    char content_id[48] = "UP0001-NASIVA000_00-0000000000000000";
    if (hdr && hlen >= 0x54 && hdr[0] == 0x7F && hdr[1] == 'P' && hdr[2] == 'K' && hdr[3] == 'G') {
        char tmp_cid[40]; memcpy(tmp_cid, hdr + 0x30, 36); tmp_cid[36] = '\0';
        if (strlen(tmp_cid) >= 9) snprintf(content_id, sizeof(content_id), "%s", tmp_cid);
    }
    if (hdr) free(hdr);

    fs_mkdir_p("/dev_hdd0/vsh/game_pkg");
    char task_dir[MAX_PATH_LEN] = "";
    for (int id = 1; id <= 99; id++) {
        snprintf(task_dir, sizeof(task_dir), "/dev_hdd0/vsh/game_pkg/800000%02d", id);
        if (!fs_path_exists(task_dir)) break;
    }
    fs_mkdir_p(task_dir);

    char dst_pkg[MAX_PATH_LEN];
    snprintf(dst_pkg, sizeof(dst_pkg), "%s/%s", task_dir, pkg_name);

    int linked = 0;
#ifdef __lv2ppu__
    if (strncmp(pkg_path, "/dev_hdd0/", 10) == 0) {
        if (ps3_lv2_link(pkg_path, dst_pkg) == 0) linked = 1;
    }
#endif
    uint64_t pkg_size = 0;
    CopyTask t; memset(&t, 0, sizeof(t));
    int tc = 0;
    fs_collect_copy_tasks(pkg_path, dst_pkg, &t, &tc, 1, &pkg_size);
    if (!linked) {
        int rc = fs_execute_copy_queue(&t, tc, pkg_size, on_progress, check_cancel, userdata, NULL, err_out, err_len);
        if (rc != 0) { fs_delete_recursive(task_dir); return rc; }
    }

    uint8_t pdb[2048]; memset(pdb, 0, sizeof(pdb));
    size_t pos = 4;
    pos = pdb_append_u32(pdb, pos, 0x00000064, 0);
    pos = pdb_append_u32(pdb, pos, 0x00000065, 0);
    pos = pdb_append_u32(pdb, pos, 0x00000066, 0);
    pos = pdb_append_u32(pdb, pos, 0x00000068, 0);
    pos = pdb_append_str(pdb, pos, 0x00000069, pkg_name);
    pos = pdb_append_str(pdb, pos, 0x000000CB, pkg_name);
    pos = pdb_append_u64(pdb, pos, 0x000000CE, pkg_size);
    pos = pdb_append_str(pdb, pos, 0x000000D0, content_id);
    pos = pdb_append_u64(pdb, pos, 0x000000FA, pkg_size);

    char p_d0[MAX_PATH_LEN], p_d1[MAX_PATH_LEN], p_f0[MAX_PATH_LEN];
    snprintf(p_d0, sizeof(p_d0), "%s/d0.pdb", task_dir);
    snprintf(p_d1, sizeof(p_d1), "%s/d1.pdb", task_dir);
    snprintf(p_f0, sizeof(p_f0), "%s/f0.pdb", task_dir);

    write_raw_file(p_d0, pdb, pos);
    write_raw_file(p_d1, pdb, pos);
    write_raw_file(p_f0, NULL, 0);
    return 0;
}
