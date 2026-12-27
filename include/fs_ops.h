#ifndef PS3FM_FS_OPS_H
#define PS3FM_FS_OPS_H

#include <stdint.h>
#include <stddef.h>

#define MAX_PATH_LEN     512
#define MAX_ENTRIES      1024
#define MAX_SPLIT_PARTS  64
#define MAX_COPY_SUMMARY 32
#define COPY_BUF_SIZE    (1024 * 1024) /* 1 MB 64-byte aligned: throughput USB NTFS -> HDD maksimal */

typedef struct {
    char     name[256];
    uint64_t size;
    int      is_dir;
    int      selected;
} FileEntry;

typedef struct {
    char     src_path[MAX_PATH_LEN];
    char     dst_path[MAX_PATH_LEN];
    uint64_t file_size;
    int      split_parts; /* 0 = file normal; >=2 = split ISO (.0, .1, ...) otomatis digabung ke dst_path */
} CopyTask;

typedef struct {
    char     name[256];
    uint64_t size_bytes;
    uint32_t elapsed_sec;
    int      merged_parts;
} CopySummaryItem;

typedef struct {
    int             count;
    CopySummaryItem items[MAX_COPY_SUMMARY];
    uint64_t        total_bytes;
    uint32_t        total_sec;
    double          avg_mbps;
    int             total_tasks;
    int             verified_files;
} CopySummary;

typedef struct {
    int      current_index;
    int      total_files;
    char     current_name[256];

    uint64_t current_file_size;
    uint64_t current_file_copied;

    uint64_t total_bytes;
    uint64_t total_copied;

    double   speed_mbps;
    uint32_t eta_seconds;
    int      cancelled;
} CopyProgress;

typedef void (*ProgressCallback)(const CopyProgress *prog, void *userdata);
typedef int  (*CancelCheckCallback)(void *userdata);
typedef void (*DeleteProgressCallback)(int current_idx, int total_items, const char *name, void *userdata);

int  calc_percent_u64(uint64_t copied, uint64_t total);
void format_bytes_str(uint64_t bytes, char *out, size_t out_len);
void format_eta_str(uint32_t seconds, char *out, size_t out_len);
void format_duration_str(uint32_t seconds, char *out, size_t out_len);
int  extract_ps3_title_id(const char *filename, char out_id[10]);

/* Deteksi apakah path adalah file split ISO pertama (.iso.0) atau lanjutan (.iso.1..9) */
int  is_split_iso_first(const char *path, char *base_iso_out, size_t out_len);
int  is_split_iso_cont(const char *path);

int  fs_ntfs_mount_all(void);
void fs_ntfs_unmount_all(void);
int  fs_ntfs_unmount_one(const char *mount_name);
int  fs_eject_fat32_usb(const char *dev_path);
int  fs_eject_all_usb(int *ntfs_done, int *fat32_done);
int  fs_get_ntfs_count(void);
const char *fs_get_ntfs_name(int index);

int  fs_exfat_mount_all(void);
void fs_exfat_unmount_all(void);
int  fs_exfat_unmount_one(const char *mount_name);
int  fs_get_exfat_count(void);
const char *fs_get_exfat_name(int index);
int  fs_is_exfat_path(const char *path);
int  fs_exfat_resolve_path(const char *path, char *ff_out, size_t out_len);
void fs_get_usb_diag(char *out, size_t out_len);

int  fs_list_dir(const char *path, FileEntry *entries, int max_entries);
int  fs_mkdir_p(const char *path);
int  fs_count_tree_items(const char *path);
uint64_t fs_calc_dir_size_and_count(const char *path, int *item_count_out);
int  fs_delete_recursive(const char *path);
int  fs_delete_recursive_cb(const char *path, int *done_cnt, int total_est,
                            DeleteProgressCallback on_del, void *userdata);
int  fs_path_exists(const char *path);
unsigned char *fs_read_small_file(const char *path, size_t max_bytes, size_t *out_len);

int  fs_collect_copy_tasks(const char *src_path, const char *dst_path,
                           CopyTask *tasks, int *task_count, int max_tasks,
                           uint64_t *total_bytes_out);

int  fs_execute_copy_queue(const CopyTask *tasks, int task_count, uint64_t total_bytes,
                           ProgressCallback on_progress,
                           CancelCheckCallback check_cancel,
                           void *userdata,
                           CopySummary *summary_out,
                           char *err_out, size_t err_len);

int  fs_queue_pkg_for_xmb(const char *pkg_path, const char *pkg_name,
                          ProgressCallback on_progress,
                          CancelCheckCallback check_cancel,
                          void *userdata,
                          char *err_out, size_t err_len);

int  pkg_is_same_series(const char *name_a, const char *name_b);


#define MAX_INSTALLED_GAMES 512
#define MAX_RELATED_PATHS   16

typedef struct {
    char     title[128];
    char     title_id[16];
    char     category[8];   /* "ISO", "JB", "OFW", "PSN" */
    char     main_path[MAX_PATH_LEN];
    uint64_t size;          /* ukuran total game (+ gamedata/cache) */
    int      size_known;    /* 1 jika ukuran sudah dihitung */
    int      item_count;    /* estimasi jumlah file+folder (untuk percepat hapus tanpa pre-scan) */
    int      related_count; /* jumlah folder gamedata/cache tambahan di /dev_hdd0/game */
    int      selected;
} InstalledGame;

int  fs_read_param_sfo(const char *sfo_path, char *title_out, size_t title_len,
                       char *title_id_out, size_t id_len,
                       char *category_out, size_t cat_len);
int  fs_scan_installed_games(const char *hdd_root, InstalledGame *games, int max_games);
int  fs_find_related_game_paths(const char *hdd_root, const InstalledGame *game,
                                char out_paths[][MAX_PATH_LEN], int max_paths);

#define MAX_JUNK_ITEMS 128

typedef struct {
    char     label[128];
    char     tag[24];
    char     path[MAX_PATH_LEN];
    uint64_t size;
    int      item_count;
    int      selected;
} JunkItem;

int  fs_scan_junk_items(const char *hdd_root, JunkItem *items, int max_items);


int      fs_get_disk_space(const char *path, uint64_t *total_out, uint64_t *free_out);
uint64_t parse_size_from_name(const char *name);


typedef struct {
    int      cpu_c;
    int      rsx_c;
    int      fan_pct;
    int      is_hen;
    uint64_t free_ram_bytes;
    int      syscon_ok;
    uint32_t total_runtime_sec;
    uint32_t bringup_count;
    uint32_t shutdown_count;
    uint32_t improper_shutdowns;
    char     ps3_model[24]; /* misal "CECH-25xx Slim", "CECH-42xx S.Slim" */
} Ps3SysInfo;

void fs_get_ps3_sysinfo(Ps3SysInfo *info);

#endif /* PS3FM_FS_OPS_H */
