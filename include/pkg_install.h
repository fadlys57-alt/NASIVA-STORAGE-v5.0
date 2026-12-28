#ifndef PS3FM_PKG_INSTALL_H
#define PS3FM_PKG_INSTALL_H

#include "fs_ops.h"
#include <stdint.h>
#include <stddef.h>

#define MAX_PKG_QUEUE 64

typedef struct {
    int      pkg_index;         /* 1-based current PKG index */
    int      pkg_total;         /* total PKGs in queue */
    char     pkg_name[256];     /* current PKG filename */
    char     next_pkg_name[256];/* next PKG filename (empty if last) */
    char     cur_entry[256];    /* current internal file path being extracted */

    uint64_t pkg_copied;        /* bytes extracted in current PKG */
    uint64_t pkg_size;          /* total data bytes in current PKG */

    uint64_t queue_copied;      /* total bytes extracted across queue */
    uint64_t queue_total;       /* total bytes across all PKGs in queue */

    double   speed_mbps;        /* live EMA speed in MB/s */
    uint32_t eta_seconds;       /* estimated remaining seconds for entire queue */
    uint32_t elapsed_seconds;   /* elapsed seconds since queue start */
    int      cancelled;
} PkgInstallProgress;

typedef struct {
    char     name[256];
    char     base_group[128];   /* nama grup file multi-part (mis. GEMBOX PATCH SUMMER 27) */
    char     title_id[16];
    uint64_t size_bytes;
    uint32_t elapsed_sec;
    int      parts_count;
    int      multi_tid;         /* 1 jika menggabungkan beberapa Title ID (CFW2OFW / Gembox) */
    int      ok;                /* 1 = Berhasil, 0 = Gagal */
    char     err_msg[96];
} PkgInstallResultItem;

typedef struct {
    int                  count;
    int                  ok_count;
    int                  fail_count;
    int                  micro_queued;   /* number of tiny micro-PKGs queued for 1s XMB icon registration */
    uint64_t             total_bytes;
    uint32_t             total_sec;
    double               avg_mbps;
    PkgInstallResultItem items[MAX_PKG_QUEUE];
} PkgInstallSummary;

typedef void (*PkgProgressCallback)(const PkgInstallProgress *prog, void *userdata);
typedef int  (*PkgCancelCallback)(void *userdata);

/* Ekstrak & instal langsung satu atau beberapa file .PKG (Retail AES-128-CTR & Debug SHA-1)
 * dari USB FAT32 / NTFS / HDD0 langsung ke /dev_hdd0/game/<TITLE_ID>/ (atau path ../dev_hdd0/...)
 * dengan kecepatan streaming tinggi, live speed/ETA, dan pembuatan micro-PKG otomatis untuk ikon XMB.
 * Return: 0 = selesai (cek summary_out), 1 = dibatalkan user, <0 = error fatal. */
int pkg_install_queue_direct(const char pkg_paths[][MAX_PATH_LEN],
                             const char pkg_names[][256],
                             int pkg_count,
                             const char *hdd_root,
                             PkgProgressCallback on_progress,
                             PkgCancelCallback check_cancel,
                             void *userdata,
                             PkgInstallSummary *summary_out);

/* Utility: bangun micro-PKG Debug (~2-35 KB) berisi PARAM.SFO (+ ICON0.PNG opsional)
 * agar XMB dapat mendaftarkan ikon game dalam 1 detik tanpa Rebuild Database. */
int pkg_build_micro_pkg(const char *content_id,
                        const char *game_dir,
                        const char *out_pkg_path);

#endif
