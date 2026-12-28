#include "gfx.h"
#include "fs_ops.h"
#include "ps3_ntfs_ro.h"
#include "save_resign.h"
#include "hdd_health.h"
#include "pkg_install.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <io/pad.h>
#include <sysutil/sysutil.h>
#ifdef __lv2ppu__
#include <sys/file.h>
#endif

#define MAX_DEVICES   12
#define MAX_TASKS     65536
#define MAX_CLIPBOARD 256
#define VISIBLE_ROWS  7

#define PAD_X         54
#define PAD_Y         22

typedef struct {
    char label[48];
    char tag[16];
    char path[MAX_PATH_LEN];
    int  icon;
} DeviceItem;

static volatile int g_running = 1;
static volatile int g_xmb_open = 0;
static volatile int g_need_redraw = 0;
static volatile int g_copy_paused = 0;
static uint64_t g_copy_batch_start_ms = 0;
static CopyProgress g_last_prog;
static void        *g_last_prog_ud = NULL;
static Ps3SysInfo   g_sysinfo;
static uint64_t     g_start_ms = 0;

static DeviceItem g_devices[MAX_DEVICES];
static int        g_dev_count = 0;
static int        g_dev_cur   = 0;
static uint32_t   g_usb_mask  = 0;
static uint32_t   g_ejected_fat32_mask = 0;

#define USB_PICK_SPEED 0
#define USB_PICK_EJECT 1

typedef struct {
    char     label[48];
    char     tag[16];
    char     path[MAX_PATH_LEN];
    char     mount_name[48];
    uint64_t free_bytes;
    int      is_all;
} UsbPickItem;

static HddHealthInfo  g_hdd_health;
static int            g_hdd_health_loaded = 0;
static UsbSpeedResult g_usb_speed;
static UsbPickItem    g_usb_pick[MAX_DEVICES + 2];
static int            g_usb_pick_count = 0;
static int            g_usb_pick_cur   = 0;
static int            g_usb_pick_mode  = USB_PICK_SPEED;
static int            g_usb_hdr_state  = 0; /* 0=tidak ada, 1=terpasang (belum teruji), 2=teruji */
static int            g_usb_hdr_rating = USB_SPEED_OPTIMAL;
static double         g_usb_hdr_mbps   = 0.0;

static char      g_cur_path[MAX_PATH_LEN] = "/dev_hdd0";
static FileEntry g_entries[MAX_ENTRIES];
static int       g_entry_count = 0;
static int       g_entry_cur   = 0;
static int       g_entry_scroll = 0;

/* Fokus UI: 0=Files, 1=Devices, 2=Options, 3=Confirm PKG Install, 4=Ready to Install XMB, 5=Error Popup */
static int       g_focus = 0;
static int       g_menu_cur = 0;
static int       g_modal_btn = 0; /* 0=Left/Primary, 1=Right/Cancel */

static char      g_clip_paths[MAX_CLIPBOARD][MAX_PATH_LEN];
static char      g_clip_names[MAX_CLIPBOARD][256];
static char      g_clip_labels[MAX_CLIPBOARD][256];
static int       g_clip_count = 0;
static int       g_clip_is_cut = 0;

typedef struct {
    char     label[256];
    int      start_task;   /* 1-based task index awal */
    int      end_task;     /* 1-based task index akhir */
    uint64_t bytes_before; /* akumulasi byte antrean sebelum game ini */
    uint64_t total_bytes;  /* total byte game ini (estimasi/scan) */
    uint64_t actual_bytes; /* byte riil yang tersalin untuk game ini */
    uint32_t actual_sec;   /* waktu riil (detik) untuk game ini */
    uint64_t start_bytes;  /* total_copied saat game ini mulai */
    uint64_t start_ms;     /* timestamp ms saat game ini mulai */
    int      started;
    int      file_count;
} GameGroup;

typedef struct {
    GameGroup groups[MAX_COPY_SUMMARY];
    int       count;
    int       active;      /* 1 jika menyalin folder game (tampilkan nama folder game di progress) */
    int       cur_group;   /* indeks grup yang sedang aktif disalin (-1 jika belum mulai) */
} CopyDisplayCtx;

/* Antrean PKG untuk Confirm & Auto-Install Multi-Part */
static char      g_pkg_paths[64][MAX_PATH_LEN];
static char      g_pkg_names[64][256];
static uint64_t           g_pkg_total_sz = 0;
static int                g_pkg_count = 0;
static PkgInstallSummary  g_pkg_summary;
static PkgInstallProgress g_last_pkg_prog;
static int                g_pkg_res_scroll = 0;

static char      g_toast[160] = "";
static char      g_err_modal_msg[256] = "";
static CopySummary g_copy_summary;
static char          g_info_modal_title[64] = "";
static char          g_info_modal_msg[160] = "";
static int           g_last_copy_to_game = 0;
static uint64_t      g_hdd_total         = 0;
static uint64_t      g_hdd_free          = 0;
static uint64_t      g_cur_dev_total     = 0;
static uint64_t      g_cur_dev_free      = 0;

static InstalledGame g_games[MAX_INSTALLED_GAMES];
static int           g_game_count      = 0;
static int           g_games_mode      = 0;

#define GAME_CACHE_PATH  "/dev_hdd0/tmp/nasiva_games_cache.bin"
#define GAME_CACHE_MAGIC 0x4E535643U
#define GAME_CACHE_VER   1U

typedef struct {
    char     main_path[MAX_PATH_LEN];
    int      related_count;
    uint64_t size;
    int      item_count;
} GameSizeCacheEntry;

typedef struct {
    uint32_t           magic;
    uint32_t           version;
    int                count;
    GameSizeCacheEntry items[MAX_INSTALLED_GAMES];
} GameSizeCacheFile;

static GameSizeCacheFile g_size_cache;
static int               g_size_cache_loaded = 0;
static SavedataEntry g_saves[MAX_SAVEDATA_LIST];
static int           g_save_count      = 0;
static int           g_saves_mode      = 0;
static char          g_entry_titles[MAX_ENTRIES][128];
static char          g_del_paths[256][MAX_PATH_LEN];
static int           g_del_done_xmb_count = 0;
static int           g_del_done_other_count = 0;
static int           g_del_done_game_count = 0;
static uint64_t      g_del_done_bytes = 0;
static char          g_del_done_first_title[128] = "";
static int           g_del_path_count  = 0;
static int           g_del_game_count  = 0;
static int           g_del_cache_count = 0;
static char          g_del_first_title[128] = "";
static uint64_t      g_del_total_bytes      = 0;
static int           g_del_est_items        = 0;

static int           g_sort_mode            = 0; /* 0=A-Z, 1=Terbesar, 2=Terkecil */
static JunkItem      g_junk_items[MAX_JUNK_ITEMS];
static int           g_junk_count           = 0;
static int           g_junk_cur             = 0;
static int           g_junk_scroll          = 0;

static const char *MENU_ITEMS[] = {
    "Copy to PS3ISO (HDD0)",
    "Copy to game (HDD0)",
    "Copy & Resign Savedata",
    "Backup Savedata ke USB",
    "Install PKG Langsung (Satuan)",
    "Install PKG Langsung (Multi / Parts)",
    "Copy",
    "Cut (Move)",
    "Paste here",
    "New folder",
    "Delete",
    "Select all",
    "Urutkan Daftar (A-Z / Ukuran)",
    "Refresh devices",
    "Cek Kesehatan HDD Internal",
    "Tes Kecepatan USB",
    "Bersihkan Sampah & Cache",
    "Eject USB (Pilih Drive)",
    "Rebuild Database"
};
#define MENU_COUNT 19

static void sysutil_cb(u64 status, u64 param, void *userdata) {
    (void)param; (void)userdata;
    if (status == SYSUTIL_EXIT_GAME) g_running = 0;
    else if (status == SYSUTIL_DRAW_BEGIN) { g_xmb_open = 1; }
    else if (status == SYSUTIL_DRAW_END)   { g_xmb_open = 0; g_need_redraw = 1; }
}

static uint64_t now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static uint32_t probe_usb_mask(void) {
    uint32_t m = 0;
    for (int u = 0; u < 8; u++) {
        char pth[32]; snprintf(pth, sizeof(pth), "/dev_usb00%d", u);
        if (fs_path_exists(pth)) m |= (1U << u);
    }
    return m;
}

static int has_ext(const char *name, const char *ext) {
    size_t nl = strlen(name), el = strlen(ext);
    return (nl >= el && strcasecmp(name + nl - el, ext) == 0);
}

static const char *get_ext_label(const FileEntry *e) {
    if (e->is_dir) return "Folder";
    const char *dot = strrchr(e->name, '.');
    return (dot && dot[1]) ? (dot + 1) : "file";
}

static int get_file_icon(const FileEntry *e, char *badge_out) {
    badge_out[0] = '\0';
    if (e->is_dir) return ICON_FOLDER;
    if (has_ext(e->name, ".iso") || has_ext(e->name, ".bin")) return ICON_ISO;
    if (has_ext(e->name, ".pkg")) return ICON_PKG;
    const char *dot = strrchr(e->name, '.');
    if (dot && dot[1] >= '0' && dot[1] <= '9' && dot[2] == '\0') {
        badge_out[0] = dot[1]; badge_out[1] = '\0';
        return ICON_SPLIT;
    }
    return ICON_FILE;
}

static void refresh_disk_space(void) {
    fs_get_disk_space("/dev_hdd0/", &g_hdd_total, &g_hdd_free);
    if (g_cur_path[0] == '@' || strncmp(g_cur_path, "/dev_hdd0", 9) == 0) {
        g_cur_dev_total = 0;
        g_cur_dev_free  = g_hdd_free;
    } else {
        fs_get_disk_space(g_cur_path, &g_cur_dev_total, &g_cur_dev_free);
    }
}

static uint64_t calc_selected_bytes(void) {
    uint64_t tot = 0;
    for (int i = 0; i < g_entry_count; i++) {
        if (!g_entries[i].selected) continue;
        if (g_entries[i].size > 0) {
            tot += g_entries[i].size;
        } else if (g_entries[i].is_dir) {
            tot += parse_size_from_name(g_entries[i].name);
        }
    }
    return tot;
}

static void show_busy_modal(const char *title, const char *subtitle, const char *detail, int pct);

static void game_cache_load(void) {
    if (g_size_cache_loaded) return;
    g_size_cache_loaded = 1;
    memset(&g_size_cache, 0, sizeof(g_size_cache));
    g_size_cache.magic   = GAME_CACHE_MAGIC;
    g_size_cache.version = GAME_CACHE_VER;
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(GAME_CACHE_PATH, SYS_O_RDONLY, &fd, 0, NULL, 0) == 0) {
        u64 nread = 0;
        GameSizeCacheFile *tmp = (GameSizeCacheFile *)malloc(sizeof(GameSizeCacheFile));
        if (tmp) {
            if (sysLv2FsRead(fd, tmp, sizeof(GameSizeCacheFile), &nread) == 0 &&
                nread == sizeof(GameSizeCacheFile) &&
                tmp->magic == GAME_CACHE_MAGIC && tmp->version == GAME_CACHE_VER &&
                tmp->count >= 0 && tmp->count <= MAX_INSTALLED_GAMES) {
                memcpy(&g_size_cache, tmp, sizeof(GameSizeCacheFile));
            }
            free(tmp);
        }
        sysLv2FsClose(fd);
    }
#else
    FILE *fp = fopen(GAME_CACHE_PATH, "rb");
    if (fp) {
        GameSizeCacheFile *tmp = (GameSizeCacheFile *)malloc(sizeof(GameSizeCacheFile));
        if (tmp) {
            if (fread(tmp, 1, sizeof(GameSizeCacheFile), fp) == sizeof(GameSizeCacheFile) &&
                tmp->magic == GAME_CACHE_MAGIC && tmp->version == GAME_CACHE_VER &&
                tmp->count >= 0 && tmp->count <= MAX_INSTALLED_GAMES) {
                memcpy(&g_size_cache, tmp, sizeof(GameSizeCacheFile));
            }
            free(tmp);
        }
        fclose(fp);
    }
#endif
}

static void game_cache_save(void) {
    g_size_cache.magic   = GAME_CACHE_MAGIC;
    g_size_cache.version = GAME_CACHE_VER;
    fs_mkdir_p("/dev_hdd0/tmp");
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(GAME_CACHE_PATH, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) == 0) {
        u64 written = 0;
        sysLv2FsWrite(fd, &g_size_cache, sizeof(GameSizeCacheFile), &written);
        sysLv2FsClose(fd);
    }
#else
    FILE *fp = fopen(GAME_CACHE_PATH, "wb");
    if (fp) {
        fwrite(&g_size_cache, 1, sizeof(GameSizeCacheFile), fp);
        fclose(fp);
    }
#endif
}

static int game_cache_find(const char *main_path, int related_count, uint64_t *size_out, int *items_out) {
    for (int i = 0; i < g_size_cache.count; i++) {
        if (g_size_cache.items[i].related_count == related_count &&
            strcmp(g_size_cache.items[i].main_path, main_path) == 0) {
            if (size_out)  *size_out  = g_size_cache.items[i].size;
            if (items_out) *items_out = g_size_cache.items[i].item_count;
            return 1;
        }
    }
    return 0;
}

static void game_cache_upsert(const char *main_path, int related_count, uint64_t size, int item_count) {
    for (int i = 0; i < g_size_cache.count; i++) {
        if (strcmp(g_size_cache.items[i].main_path, main_path) == 0) {
            g_size_cache.items[i].related_count = related_count;
            g_size_cache.items[i].size          = size;
            g_size_cache.items[i].item_count    = item_count;
            return;
        }
    }
    if (g_size_cache.count < MAX_INSTALLED_GAMES) {
        GameSizeCacheEntry *ce = &g_size_cache.items[g_size_cache.count++];
        memset(ce, 0, sizeof(*ce));
        snprintf(ce->main_path, sizeof(ce->main_path), "%s", main_path);
        ce->related_count = related_count;
        ce->size          = size;
        ce->item_count    = item_count;
    }
}

static void ensure_game_size_computed(int idx) {
    if (idx < 0 || idx >= g_game_count) return;
    InstalledGame *gm = &g_games[idx];
    if (gm->size_known) {
        g_entries[idx].size = gm->size;
        return;
    }
    char rel[MAX_RELATED_PATHS][MAX_PATH_LEN];
    int rc = fs_find_related_game_paths("/dev_hdd0", gm, rel, MAX_RELATED_PATHS);
    uint64_t tot_sz = 0;
    int tot_items = 0;
    for (int r = 0; r < rc; r++) {
        tot_sz += fs_calc_dir_size_and_count(rel[r], &tot_items);
    }
    gm->size       = tot_sz;
    gm->item_count = (tot_items > 0) ? tot_items : 1;
    gm->size_known = 1;
    g_entries[idx].size = tot_sz;
}

static const char *get_sort_label(void) {
    if (g_sort_mode == 1) return "Terbesar";
    if (g_sort_mode == 2) return "Terkecil";
    return "A-Z";
}

static uint64_t entry_effective_size(const FileEntry *e) {
    if (!e) return 0;
    if (e->size > 0) return e->size;
    if (e->is_dir) return parse_size_from_name(e->name);
    return 0;
}

static int build_entry_cover_info(int idx, char *key_out, size_t klen,
                                  char *path_out, size_t plen,
                                  char *tid_out, size_t tlen, int *is_dir_out) {
    if (idx < 0 || idx >= g_entry_count) return 0;
    if (tid_out && tlen > 0) tid_out[0] = '\0';
    if (g_games_mode && idx < g_game_count) {
        snprintf(path_out, plen, "%s", g_games[idx].main_path);
        snprintf(key_out, klen, "%s", g_games[idx].main_path);
        if (tid_out && tlen > 0) snprintf(tid_out, tlen, "%s", g_games[idx].title_id);
        *is_dir_out = (strcmp(g_games[idx].category, "ISO") != 0) ? 1 : 0;
        return 1;
    }
    if (g_saves_mode && idx < g_save_count) {
        snprintf(path_out, plen, "%s", g_saves[idx].full_path);
        snprintf(key_out, klen, "%s", g_saves[idx].full_path);
        if (tid_out && tlen > 0) snprintf(tid_out, tlen, "%s", g_saves[idx].title_id);
        *is_dir_out = 1;
        return 1;
    }
    const FileEntry *e = &g_entries[idx];
    if (!e->is_dir) {
        int elig = has_ext(e->name, ".iso") || has_ext(e->name, ".bin") ||
                   has_ext(e->name, ".pkg") || has_ext(e->name, ".0");
        if (!elig) return 0;
    }
    size_t pl = strlen(g_cur_path);
    const char *sep = (pl > 0 && g_cur_path[pl - 1] == '/') ? "" : "/";
    snprintf(path_out, plen, "%s%s%s", g_cur_path, sep, e->name);
    snprintf(key_out, klen, "%s", path_out);
    *is_dir_out = e->is_dir ? 1 : 0;
    return 1;
}

static int cmp_game_sort(const void *a, const void *b) {
    const InstalledGame *ga = (const InstalledGame *)a;
    const InstalledGame *gb = (const InstalledGame *)b;
    if (g_sort_mode == 1) {
        if (gb->size != ga->size) return (gb->size > ga->size) ? 1 : -1;
    } else if (g_sort_mode == 2) {
        if (ga->size_known != gb->size_known) return ga->size_known ? -1 : 1;
        if (ga->size != gb->size) return (ga->size > gb->size) ? 1 : -1;
    }
    return strcasecmp(ga->title, gb->title);
}

typedef struct {
    FileEntry entry;
    char      title[128];
} SortableEntry;

static int cmp_entry_sort(const void *a, const void *b) {
    const SortableEntry *sa = (const SortableEntry *)a;
    const SortableEntry *sb = (const SortableEntry *)b;
    if (g_sort_mode == 1) {
        uint64_t sza = entry_effective_size(&sa->entry);
        uint64_t szb = entry_effective_size(&sb->entry);
        if (szb != sza) return (szb > sza) ? 1 : -1;
    } else if (g_sort_mode == 2) {
        uint64_t sza = entry_effective_size(&sa->entry);
        uint64_t szb = entry_effective_size(&sb->entry);
        if (sza != szb) return (sza > szb) ? 1 : -1;
    } else {
        if (sa->entry.is_dir != sb->entry.is_dir) return sb->entry.is_dir - sa->entry.is_dir;
    }
    const char *na = sa->title[0] ? sa->title : sa->entry.name;
    const char *nb = sb->title[0] ? sb->title : sb->entry.name;
    return strcasecmp(na, nb);
}

static void apply_current_sort(void) {
    if (g_entry_count <= 1) return;
    if (g_games_mode && g_game_count > 1) {
        for (int i = 0; i < g_game_count; i++) g_games[i].selected = g_entries[i].selected;
        qsort(g_games, (size_t)g_game_count, sizeof(InstalledGame), cmp_game_sort);
        for (int i = 0; i < g_game_count; i++) {
            memset(&g_entries[i], 0, sizeof(FileEntry));
            snprintf(g_entries[i].name, sizeof(g_entries[i].name), "%s", g_games[i].title);
            g_entries[i].size     = g_games[i].size;
            g_entries[i].is_dir   = (strcmp(g_games[i].category, "ISO") != 0);
            g_entries[i].selected = g_games[i].selected;
        }
    } else if (!g_saves_mode) {
        SortableEntry *tmp = (SortableEntry *)malloc((size_t)g_entry_count * sizeof(SortableEntry));
        if (!tmp) return;
        for (int i = 0; i < g_entry_count; i++) {
            tmp[i].entry = g_entries[i];
            memcpy(tmp[i].title, g_entry_titles[i], sizeof(tmp[i].title));
        }
        qsort(tmp, (size_t)g_entry_count, sizeof(SortableEntry), cmp_entry_sort);
        for (int i = 0; i < g_entry_count; i++) {
            g_entries[i] = tmp[i].entry;
            memcpy(g_entry_titles[i], tmp[i].title, sizeof(g_entry_titles[i]));
        }
        free(tmp);
    }
    g_entry_cur = 0;
    g_entry_scroll = 0;
}

static void cycle_sort_mode(void) {
    g_sort_mode = (g_sort_mode + 1) % 3;
    apply_current_sort();
    snprintf(g_toast, sizeof(g_toast), "Urutan daftar diubah ke: %s", get_sort_label());
}

static void reload_files(void) {
    /* Pertahankan cover cache tetap hangat agar pindah folder tidak perlu decode ulang (0 ms) */
    if (strcmp(g_cur_path, "@GAMES") == 0) {
        g_games_mode = 1;
        g_saves_mode = 0;
        game_cache_load();
        if (g_size_cache.count == 0) {
            show_busy_modal("Memindai Game Internal...", "Membaca daftar game terpasang di /dev_hdd0...",
                            "Scan pertama kali (hasil otomatis di-cache)", 2);
        }
        g_game_count = fs_scan_installed_games("/dev_hdd0", g_games, MAX_INSTALLED_GAMES);
        g_entry_count = g_game_count;

        int uncached = 0;
        for (int i = 0; i < g_game_count; i++) {
            uint64_t csz = 0;
            int citems = 0;
            if (!g_games[i].size_known &&
                game_cache_find(g_games[i].main_path, g_games[i].related_count, &csz, &citems)) {
                g_games[i].size       = csz;
                g_games[i].item_count = citems;
                g_games[i].size_known = 1;
            }
            if (!g_games[i].size_known) uncached++;
        }

        if (uncached > 0) {
            int done_u = 0;
            uint64_t last_ui = 0;
            for (int i = 0; i < g_game_count; i++) {
                if (g_games[i].size_known) continue;
                done_u++;
                uint64_t tnow = now_ms();
                if (done_u == 1 || done_u == uncached || (tnow - last_ui) >= 140ULL) {
                    char sub[96];
                    int pct = (done_u * 100) / uncached;
                    snprintf(sub, sizeof(sub), "Membaca ukuran game %d / %d (%d%%) - otomatis di-cache",
                             done_u, uncached, pct);
                    show_busy_modal("Memindai Game Internal...", sub, g_games[i].title, pct);
                    last_ui = tnow;
                }
                ensure_game_size_computed(i);
                game_cache_upsert(g_games[i].main_path, g_games[i].related_count,
                                  g_games[i].size, g_games[i].item_count);
            }
            show_busy_modal("Memindai Game Internal...", "Menyimpan cache daftar game...", "Selesai 100%", 100);
            game_cache_save();
        }

        for (int i = 0; i < g_game_count; i++) {
            memset(&g_entries[i], 0, sizeof(FileEntry));
            snprintf(g_entries[i].name, sizeof(g_entries[i].name), "%s", g_games[i].title);
            g_entries[i].size   = g_games[i].size;
            g_entries[i].is_dir = (strcmp(g_games[i].category, "ISO") != 0) ? 1 : 0;
            g_entries[i].selected = 0;
        }
    } else if (strcmp(g_cur_path, "@SAVES") == 0) {
        g_games_mode = 0;
        g_game_count = 0;
        g_saves_mode = 1;
        g_save_count = fs_scan_savedata(save_resign_get_user_dir(), g_saves, MAX_SAVEDATA_LIST);
        g_entry_count = g_save_count;
        for (int i = 0; i < g_save_count; i++) {
            memset(&g_entries[i], 0, sizeof(FileEntry));
            snprintf(g_entries[i].name, sizeof(g_entries[i].name), "%s", g_saves[i].title);
            g_entries[i].is_dir = 1;
            g_entries[i].selected = 0;
        }
    } else {
        g_games_mode = 0;
        g_game_count = 0;
        g_saves_mode = 0;
        g_save_count = 0;
        g_entry_count = fs_list_dir(g_cur_path, g_entries, MAX_ENTRIES);
        /* Jika sedang membuka folder SAVEDATA (di USB maupun HDD), baca judul game asli dari PARAM.SFO */
        int is_savedata_view = (strstr(g_cur_path, "SAVEDATA") != NULL || strstr(g_cur_path, "savedata") != NULL || strstr(g_cur_path, "Savedata") != NULL);
        size_t pl = strlen(g_cur_path);
        const char *sep = (pl > 0 && g_cur_path[pl - 1] == '/') ? "" : "/";
        for (int i = 0; i < g_entry_count; i++) {
            g_entry_titles[i][0] = '\0';
            if (is_savedata_view && g_entries[i].is_dir) {
                char sfo[MAX_PATH_LEN], title[128] = "", tid[16] = "", cat[8] = "";
                snprintf(sfo, sizeof(sfo), "%s%s%s/PARAM.SFO", g_cur_path, sep, g_entries[i].name);
                if (fs_path_exists(sfo) &&
                    fs_read_param_sfo(sfo, title, sizeof(title), tid, sizeof(tid), cat, sizeof(cat)) == 0 &&
                    title[0] != '\0') {
                    snprintf(g_entry_titles[i], sizeof(g_entry_titles[i]), "%s", title);
                }
            }
        }
    }
    if (g_sort_mode != 0) apply_current_sort();
    if (g_entry_cur >= g_entry_count) g_entry_cur = g_entry_count > 0 ? g_entry_count - 1 : 0;
    if (g_entry_cur < 0) g_entry_cur = 0;
    if (g_entry_scroll > g_entry_cur) g_entry_scroll = g_entry_cur;
    if (g_entry_count <= VISIBLE_ROWS) g_entry_scroll = 0;
    refresh_disk_space();
}

static void add_device(const char *label, const char *tag, const char *path, int icon) {
    if (g_dev_count >= MAX_DEVICES) return;
    DeviceItem *d = &g_devices[g_dev_count++];
    snprintf(d->label, sizeof(d->label), "%s", label);
    snprintf(d->tag, sizeof(d->tag), "%s", tag);
    snprintf(d->path, sizeof(d->path), "%s", path);
    d->icon = icon;
}

static void rebuild_devices(int rescan_ntfs) {
    if (rescan_ntfs) {
        g_ejected_fat32_mask = 0;
        /* Prioritaskan driver cepat NTFS RO (256 KB zero-copy DMA, 18-22+ MB/s) untuk semua HDD NTFS;
         * fallback ke libntfs_ext hanya jika tidak ada partisi NTFS yg termount (mis. ext2/3/4). */
        fs_ntfs_unmount_all();
        fs_exfat_unmount_all();
        ntfsro_unmount_all();
        fs_exfat_mount_all();
        int nro = ntfsro_mount_all();
        if (nro == 0) {
            fs_ntfs_mount_all();
        }
    }
    g_dev_count = 0;
    g_usb_mask = probe_usb_mask();
    g_ejected_fat32_mask &= g_usb_mask;

    int nc = fs_get_ntfs_count();
    for (int i = 0; i < nc; i++) {
        const char *nm = fs_get_ntfs_name(i);
        if (!nm) continue;
        char lbl[48], pth[64];
        const char *tag = (strncasecmp(nm, "ext", 3) == 0) ? "EXT" : "NTFS";
        snprintf(lbl, sizeof(lbl), "USB %s", nm);
        snprintf(pth, sizeof(pth), "%s:/", nm);
        add_device(lbl, tag, pth, ICON_USB);
    }

    int ec = fs_get_exfat_count();
    for (int i = 0; i < ec; i++) {
        const char *nm = fs_get_exfat_name(i);
        if (!nm) continue;
        char lbl[48], pth[64];
        snprintf(lbl, sizeof(lbl), "USB %s", nm);
        snprintf(pth, sizeof(pth), "%s:/", nm);
        add_device(lbl, "exFAT", pth, ICON_USB);
    }

    int rc_ro = ntfsro_get_count();
    for (int i = 0; i < rc_ro; i++) {
        const char *nm = ntfsro_get_name(i);
        if (!nm) continue;
        char lbl[48], pth[64];
        snprintf(lbl, sizeof(lbl), "USB NTFS %d", i);
        snprintf(pth, sizeof(pth), "%s:/", nm);
        add_device(lbl, "NTFS RO", pth, ICON_USB);
    }

    for (int u = 0; u < 8; u++) {
        if ((g_usb_mask & (1U << u)) && !(g_ejected_fat32_mask & (1U << u))) {
            char pth[32], lbl[32];
            snprintf(pth, sizeof(pth), "/dev_usb00%d", u);
            snprintf(lbl, sizeof(lbl), "USB fat%d", u);
            add_device(lbl, "FAT32", pth, ICON_USB);
        }
    }

    add_device("GAME INTERNAL",     "LIST", "@GAMES",             ICON_DISC);
    add_device("SAVEDATA INTERNAL", "SAVE", "@SAVES",             ICON_FOLDER);
    add_device("HDD0",              "PS3",  "/dev_hdd0",          ICON_HDD);
    add_device("PS3ISO",            "ISO",  "/dev_hdd0/PS3ISO",   ICON_DISC);
    add_device("packages",          "PS3",  "/dev_hdd0/packages", ICON_PKG);

    if (g_dev_cur >= g_dev_count) g_dev_cur = 0;
}

static void refresh_usb_header_status(void) {
    /* Cari drive USB pertama yang terpasang (NTFS/EXT atau FAT32) lalu lakukan probe cepat 4 MB */
    const char *usb_path = NULL;
    for (int i = 0; i < g_dev_count; i++) {
        if (g_devices[i].icon == ICON_USB) {
            usb_path = g_devices[i].path;
            break;
        }
    }
    if (!usb_path) {
        g_usb_hdr_state  = 0;
        g_usb_hdr_mbps   = 0.0;
        return;
    }
    double mbps = 0.0;
    int rating = -1;
    if (usb_quick_speed_probe(usb_path, &mbps, &rating) == 0) {
        g_usb_hdr_state  = 2;
        g_usb_hdr_mbps   = mbps;
        g_usb_hdr_rating = rating;
    } else {
        g_usb_hdr_state  = 1;
        g_usb_hdr_mbps   = 0.0;
    }
}

static int count_selected_entries(void) {
    int c = 0;
    for (int i = 0; i < g_entry_count; i++) if (g_entries[i].selected) c++;
    return c;
}

static void draw_main_ui(void) {
    gfx_draw_bg();

    /* --- TOP HEADER --- */
    if (!gfx_draw_app_logo(PAD_X, PAD_Y, 48)) {
        gfx_rounded_rect(PAD_X, PAD_Y, 48, 48, 12, COL_WHITE, 0, 0);
        gfx_draw_icon(PAD_X + 9, PAD_Y + 9, 30, ICON_FOLDER, NULL, 1);
    }

    gfx_text_ttf(PAD_X + 62, PAD_Y + 26, "NASIVA STORAGE", 28.0f, COL_WHITE, 1);
    char sub_hdr[64];
    if (g_sysinfo.ps3_model[0])
        snprintf(sub_hdr, sizeof(sub_hdr), "nasivabekasi.com  |  %s", g_sysinfo.ps3_model);
    else
        snprintf(sub_hdr, sizeof(sub_hdr), "nasivabekasi.com  |  2026");
    gfx_text_ttf(PAD_X + 64, PAD_Y + 46, sub_hdr, 15.0f, COL_SILVER, 0);

    time_t now = time(NULL);
    struct tm *tmv = localtime(&now);
    char clk[16];
    if (tmv) snprintf(clk, sizeof(clk), "%02d:%02d", tmv->tm_hour, tmv->tm_min);
    else     snprintf(clk, sizeof(clk), "--:--");

    int right_edge = SCREEN_W - PAD_X;
    gfx_text_right(right_edge, PAD_Y + 25, clk, 26.0f, COL_WHITE, 1);
    gfx_rounded_rect(right_edge - 178, PAD_Y + 2, 82, 28, 14, COL_DARK_GRAY, COL_CARD_BDR, 1);
    gfx_text_center(right_edge - 137, PAD_Y + 21, "v7.3.11", 13.5f, COL_WHITE, 1);

    /* Baris 1 Header (realtime): CPU, RSX, FAN %, Play Time, Total Nyala & Mati Paksa */
    uint32_t up_sec = (g_start_ms > 0) ? (uint32_t)((now_ms() - g_start_ms) / 1000ULL) : 0;
    char syscon_str[64];
    if (g_sysinfo.syscon_ok) {
        uint64_t tot_sec = (uint64_t)g_sysinfo.total_runtime_sec + (uint64_t)up_sec;
        uint32_t tot_days = (uint32_t)(tot_sec / 86400ULL);
        uint32_t tot_hrs  = (uint32_t)((tot_sec % 86400ULL) / 3600ULL);
        snprintf(syscon_str, sizeof(syscon_str), "Total:%uhr %uj | Mati Paksa:%ux",
                 tot_days, tot_hrs, g_sysinfo.improper_shutdowns);
    } else {
        snprintf(syscon_str, sizeof(syscon_str), "Total:- | Mati Paksa:-");
    }
    char top_sys[192];
    if (g_sysinfo.fan_pct > 0) {
        snprintf(top_sys, sizeof(top_sys), "CPU:%dC | RSX:%dC | FAN:%d%% | Play:%02u:%02u:%02u | %s",
                 g_sysinfo.cpu_c, g_sysinfo.rsx_c, g_sysinfo.fan_pct,
                 up_sec / 3600, (up_sec % 3600) / 60, up_sec % 60, syscon_str);
    } else {
        snprintf(top_sys, sizeof(top_sys), "CPU:%dC | RSX:%dC | Play:%02u:%02u:%02u | %s",
                 g_sysinfo.cpu_c, g_sysinfo.rsx_c,
                 up_sec / 3600, (up_sec % 3600) / 60, up_sec % 60, syscon_str);
    }
    gfx_text_right(right_edge - 190, PAD_Y + 21, top_sys, 13.0f, COL_WHITE, 1);

    /* Baris 2 Header (realtime): Pill Kesehatan HDD + HDD0 Sisa, USB Sisa, RAM, Mode PS3HEN/CFW */
    char sub_r[200], s_hfree[24], s_hcap[24], s_ufree[24], s_ram[24];
    format_bytes_str(g_hdd_free, s_hfree, sizeof(s_hfree));
    if (g_hdd_health.capacity_bytes > 0) {
        uint64_t gb_dec = (g_hdd_health.capacity_bytes + 500000000ULL) / 1000000000ULL;
        if (gb_dec >= 950ULL && gb_dec <= 1050ULL)      snprintf(s_hcap, sizeof(s_hcap), "1TB");
        else if (gb_dec >= 1000ULL)                     snprintf(s_hcap, sizeof(s_hcap), "%.1fTB", (double)gb_dec / 1000.0);
        else                                            snprintf(s_hcap, sizeof(s_hcap), "%lluGB", (unsigned long long)gb_dec);
    } else if (g_hdd_total > 0) {
        format_bytes_str(g_hdd_total, s_hcap, sizeof(s_hcap));
    } else {
        s_hcap[0] = '\0';
    }
    char cap_pill[64];
    if (s_hcap[0]) snprintf(cap_pill, sizeof(cap_pill), "Kapasitas: %s | Sisa: %s", s_hcap, s_hfree);
    else           snprintf(cap_pill, sizeof(cap_pill), "Sisa: %s", s_hfree);

    uint32_t ram_mb = (uint32_t)(g_sysinfo.free_ram_bytes / (1024ULL * 1024ULL));
    snprintf(s_ram, sizeof(s_ram), "%uMB", ram_mb);
    const char *fw_mode = g_sysinfo.is_hen ? "PS3HEN" : "CFW";
    int on_usb = (g_cur_path[0] != '@' && strncmp(g_cur_path, "/dev_hdd0", 9) != 0);
    if (on_usb && g_cur_dev_free > 0) {
        format_bytes_str(g_cur_dev_free, s_ufree, sizeof(s_ufree));
        snprintf(sub_r, sizeof(sub_r), "Sisa USB: %s | RAM: %s | %s",
                 s_ufree, s_ram, fw_mode);
    } else {
        snprintf(sub_r, sizeof(sub_r), "RAM: %s | %s | NTFS: %d",
                 s_ram, fw_mode, (fs_get_ntfs_count() + ntfsro_get_count()));
    }

    /* Pill Kesehatan HDD Internal Realtime di Header (sebelah kiri baris info storage) */
    char hdd_pill[80];
    uint32_t hp_col = COL_SILVER, hp_bg = COL_DARK_GRAY, hp_bdr = COL_CARD_BDR;
    const char *drv_t = g_hdd_health.is_ssd ? "SSD INTERNAL" : "HDD INTERNAL";
    if (g_hdd_health.smart_ok && g_hdd_health.health_pct >= 0) {
        if (g_hdd_health.status == HDD_STATUS_FAIL) {
            hp_col = COL_RED; hp_bg = COL_RED_BG; hp_bdr = COL_RED;
            if (g_hdd_health.temp_c >= 0)
                snprintf(hdd_pill, sizeof(hdd_pill), "%s %d%% KRITIS (%dC)", drv_t, g_hdd_health.health_pct, g_hdd_health.temp_c);
            else
                snprintf(hdd_pill, sizeof(hdd_pill), "%s %d%% KRITIS", drv_t, g_hdd_health.health_pct);
        } else if (g_hdd_health.status == HDD_STATUS_WARN) {
            hp_col = COL_YELLOW; hp_bg = COL_YELLOW_BG; hp_bdr = COL_YELLOW;
            if (g_hdd_health.temp_c >= 0)
                snprintf(hdd_pill, sizeof(hdd_pill), "%s %d%% WARN (%dC)", drv_t, g_hdd_health.health_pct, g_hdd_health.temp_c);
            else
                snprintf(hdd_pill, sizeof(hdd_pill), "%s %d%% WARN", drv_t, g_hdd_health.health_pct);
        } else if (!g_hdd_health.has_speed) {
            /* SMART 0 bad sector tapi tes kecepatan fisik (R1 -> KOTAK) belum dijalankan */
            hp_col = COL_LIGHT; hp_bg = COL_DARK_GRAY; hp_bdr = COL_SILVER;
            if (g_hdd_health.temp_c >= 0)
                snprintf(hdd_pill, sizeof(hdd_pill), "%s: Belum Dicek (%dC)", drv_t, g_hdd_health.temp_c);
            else
                snprintf(hdd_pill, sizeof(hdd_pill), "%s: Belum Dicek", drv_t);
        } else if (g_hdd_health.write_mbps < 10.0 || g_hdd_health.read_mbps < 15.0) {
            /* Sudah dites & terbukti lambat secara fisik */
            hp_col = COL_YELLOW; hp_bg = COL_YELLOW_BG; hp_bdr = COL_YELLOW;
            if (g_hdd_health.temp_c >= 0)
                snprintf(hdd_pill, sizeof(hdd_pill), "%s LAMBAT %.0fMB/s (%dC)", drv_t, g_hdd_health.write_mbps, g_hdd_health.temp_c);
            else
                snprintf(hdd_pill, sizeof(hdd_pill), "%s LAMBAT %.0fMB/s", drv_t, g_hdd_health.write_mbps);
        } else {
            /* SMART OK + kecepatan fisik terbukti sehat/normal */
            hp_col = COL_GREEN; hp_bg = COL_GREEN_BG; hp_bdr = COL_GREEN;
            if (g_hdd_health.temp_c >= 0)
                snprintf(hdd_pill, sizeof(hdd_pill), "%s %d%% SEHAT (%dC)", drv_t, g_hdd_health.health_pct, g_hdd_health.temp_c);
            else
                snprintf(hdd_pill, sizeof(hdd_pill), "%s %d%% SEHAT", drv_t, g_hdd_health.health_pct);
        }
    } else {
        snprintf(hdd_pill, sizeof(hdd_pill), "HDD INTERNAL: Belum Dicek");
    }
    /* Pill Status Koneksi USB (Sempurna / Cukup / Lambat / Tidak Ada) */
    char usb_pill[64];
    uint32_t up_col = COL_SILVER, up_bg = COL_DARK_GRAY, up_bdr = COL_CARD_BDR;
    if (g_usb_hdr_state == 0) {
        snprintf(usb_pill, sizeof(usb_pill), "USB: Tidak Ada");
    } else if (g_usb_hdr_state == 1) {
        snprintf(usb_pill, sizeof(usb_pill), "USB: Terpasang");
        up_col = COL_LIGHT; up_bg = COL_DARK_GRAY; up_bdr = COL_SILVER;
    } else if (g_usb_hdr_rating == USB_SPEED_OPTIMAL) {
        snprintf(usb_pill, sizeof(usb_pill), "USB: Sempurna (%.0fMB/s)", g_usb_hdr_mbps);
        up_col = COL_GREEN; up_bg = COL_GREEN_BG; up_bdr = COL_GREEN;
    } else if (g_usb_hdr_rating == USB_SPEED_NORMAL) {
        snprintf(usb_pill, sizeof(usb_pill), "USB: Cukup (%.0fMB/s)", g_usb_hdr_mbps);
        up_col = COL_YELLOW; up_bg = COL_YELLOW_BG; up_bdr = COL_YELLOW;
    } else {
        snprintf(usb_pill, sizeof(usb_pill), "USB: Lambat! Cek Kabel");
        up_col = COL_RED; up_bg = COL_RED_BG; up_bdr = COL_RED;
    }

    /* Susun sejajar rapi kiri-ke-kanan: [Kondisi HDD Internal] [Kapasitas | Sisa]  [Status USB]  Sisa USB / RAM / FW */
    int sub_w  = gfx_text_width(sub_r, 11.5f, 0);
    int up_w   = gfx_text_width(usb_pill, 11.0f, 1) + 16;
    if (up_w < 96) up_w = 96;
    int cap_w  = gfx_text_width(cap_pill, 11.0f, 1) + 16;
    if (cap_w < 110) cap_w = 110;
    int hp_w   = gfx_text_width(hdd_pill, 11.0f, 1) + 16;
    if (hp_w < 110) hp_w = 110;

    int up_x  = right_edge - sub_w - 8 - up_w;
    int cap_x = up_x - 8 - cap_w;
    int hp_x  = cap_x - 6 - hp_w;
    /* Fallback otomatis bila teks kanan terlalu panjang agar pill HDD INTERNAL tidak pernah hilang */
    if (hp_x < 280) {
        if (on_usb && g_cur_dev_free > 0) snprintf(sub_r, sizeof(sub_r), "Sisa USB: %s | %s", s_ufree, fw_mode);
        else                              snprintf(sub_r, sizeof(sub_r), "%s | NTFS: %d", fw_mode, (fs_get_ntfs_count() + ntfsro_get_count()));
        sub_w = gfx_text_width(sub_r, 11.5f, 0);
        up_x  = right_edge - sub_w - 8 - up_w;
        cap_x = up_x - 8 - cap_w;
        hp_x  = cap_x - 6 - hp_w;
    }
    gfx_text_right(right_edge, PAD_Y + 46, sub_r, 11.5f, COL_SILVER, 0);
    if (hp_x >= 265) {
        gfx_rounded_rect(hp_x, PAD_Y + 31, hp_w, 22, 11, hp_bg, hp_bdr, 1);
        gfx_text_center(hp_x + hp_w / 2, PAD_Y + 46, hdd_pill, 11.0f, hp_col, 1);
    }
    if (cap_x >= 265) {
        gfx_rounded_rect(cap_x, PAD_Y + 31, cap_w, 22, 11, COL_DARK_GRAY, COL_CARD_BDR, 1);
        gfx_text_center(cap_x + cap_w / 2, PAD_Y + 46, cap_pill, 11.0f, COL_WHITE, 1);
    }
    if (up_x >= 265) {
        gfx_rounded_rect(up_x, PAD_Y + 31, up_w, 22, 11, up_bg, up_bdr, 1);
        gfx_text_center(up_x + up_w / 2, PAD_Y + 46, usb_pill, 11.0f, up_col, 1);
    }

    /* --- LEFT SIDEBAR (DEVICES) --- */
    int sx = PAD_X, sy = 88, sw = 286, sh = 556;
    gfx_rounded_rect(sx, sy, sw, sh, 16, COL_CARD_BG, g_focus == 1 ? COL_WHITE : COL_CARD_BDR, 2);
    gfx_text_ttf(sx + 18, sy + 32, "DEVICES", 17.0f, COL_SILVER, 1);

    for (int i = 0; i < g_dev_count && i < 8; i++) {
        int dy = sy + 48 + i * 52;
        int is_cur = (i == g_dev_cur);
        int inv = (is_cur && g_focus == 1);

        if (inv)         gfx_rounded_rect(sx + 12, dy, sw - 24, 44, 12, COL_WHITE, 0, 0);
        else if (is_cur) gfx_rounded_rect(sx + 12, dy, sw - 24, 44, 12, COL_ROW_SEL, COL_SILVER, 1);

        gfx_draw_icon(sx + 24, dy + 10, 22, g_devices[i].icon, NULL, inv);
        gfx_text_ttf(sx + 52, dy + 27, g_devices[i].label, 13.5f, inv ? COL_BLACK : COL_WHITE, is_cur ? 1 : 0);
        gfx_tag_pill(sx + sw - 74, dy + 10, 52, 24,
                     inv ? COL_BLACK : COL_DARK_GRAY,
                     inv ? COL_WHITE : COL_LIGHT,
                     g_devices[i].tag);
    }

    gfx_rounded_rect(sx + 12, sy + sh - 56, sw - 24, 42, 12, COL_PATH_BG, COL_CARD_BDR, 1);
    gfx_text_center(sx + sw / 2, sy + sh - 30, "SELECT: Refresh USB/NTFS", 13.0f, COL_LIGHT, 1);

    /* --- RIGHT MAIN PANEL (FILES) --- */
    int fx = sx + sw + 16, fy = 88, fw = right_edge - fx, fh = 556;
    gfx_rounded_rect(fx, fy, fw, fh, 16, COL_CARD_BG, g_focus == 0 ? COL_WHITE : COL_CARD_BDR, 2);

    gfx_rounded_rect(fx + 16, fy + 14, fw - 270, 36, 18, COL_PATH_BG, COL_CARD_BDR, 1);
    char disp_path[80];
    if (g_games_mode) {
        snprintf(disp_path, sizeof(disp_path), "Daftar Game Terpasang (/dev_hdd0)");
    } else if (g_saves_mode) {
        char sinfo[64]; save_resign_get_info(sinfo, sizeof(sinfo));
        snprintf(disp_path, sizeof(disp_path), "Savedata PS3 (%s)", sinfo);
    } else {
        snprintf(disp_path, sizeof(disp_path), "%.48s", g_cur_path);
    }
    gfx_text_ttf(fx + 32, fy + 38, disp_path, 16.0f, COL_WHITE, 1);

    char sort_pill[32];
    snprintf(sort_pill, sizeof(sort_pill), "R2: %s", get_sort_label());
    gfx_rounded_rect(fx + fw - 244, fy + 18, 114, 28, 14,
                     g_sort_mode == 0 ? COL_DARK_GRAY : COL_ROW_SEL,
                     g_sort_mode == 0 ? COL_CARD_BDR : COL_WHITE, 1);
    gfx_text_center(fx + fw - 187, fy + 37, sort_pill, 13.0f, COL_WHITE, 1);

    int sel_cnt = count_selected_entries();
    char cnt_txt[48];
    if (sel_cnt > 0) snprintf(cnt_txt, sizeof(cnt_txt), "%d dipilih", sel_cnt);
    else             snprintf(cnt_txt, sizeof(cnt_txt), "%d item", g_entry_count);
    gfx_text_right(fx + fw - 18, fy + 38, cnt_txt, 16.0f, COL_WHITE, 1);

    int list_y = fy + 62;
    int row_h  = 60;

    if (g_entry_count == 0) {
        gfx_text_center(fx + fw / 2, list_y + 120, "Folder kosong / tekan SELECT untuk scan USB", 19.0f, COL_SILVER, 0);
    } else {
        for (int i = 0; i < VISIBLE_ROWS; i++) {
            int idx = g_entry_scroll + i;
            if (idx >= g_entry_count) break;
            const FileEntry *e = &g_entries[idx];
            int ry = list_y + i * (row_h + 4);
            int is_cur = (g_focus == 0 && idx == g_entry_cur);

            if (is_cur) {
                gfx_rounded_rect(fx + 16, ry, fw - 40, row_h, 12, COL_WHITE, 0, 0);
            } else {
                gfx_rounded_rect(fx + 16, ry, fw - 40, row_h, 12,
                                 e->selected ? COL_ROW_SEL : ((i % 2 == 0) ? COL_ROW_BG : COL_ROW_ALT),
                                 e->selected ? COL_SILVER : COL_DARK_GRAY, 1);
            }

            char bch[4];
            int ic = g_games_mode ? (strcmp(g_games[idx].category, "ISO") == 0 ? ICON_ISO : ICON_FOLDER)
                                  : get_file_icon(e, bch);
            if (g_games_mode) bch[0] = '\0';
            char cov_key[MAX_PATH_LEN], cov_path[MAX_PATH_LEN], cov_tid[16];
            int cov_dir = 0;
            const uint32_t *cov = NULL;
            if (build_entry_cover_info(idx, cov_key, sizeof(cov_key), cov_path, sizeof(cov_path),
                                       cov_tid, sizeof(cov_tid), &cov_dir)) {
                cov = gfx_peek_cover(cov_key, NULL);
            }
            if (cov) {
                gfx_rounded_rect(fx + 26, ry + 7, 46, 46, 8, COL_PATH_BG, is_cur ? COL_BLACK : COL_CARD_BDR, 1);
                gfx_blit_rgba(fx + 28, ry + 9, 42, 42, cov);
            } else {
                gfx_draw_icon(fx + 30, ry + 11, 38, ic, bch[0] ? bch : NULL, is_cur);
            }

            char nm[64];
            const char *row_title = (!g_games_mode && !g_saves_mode && g_entry_titles[idx][0]) ? g_entry_titles[idx] : e->name;
            snprintf(nm, sizeof(nm), "%.42s", row_title);
            gfx_text_ttf(fx + 82, ry + 29, nm, 19.0f, is_cur ? COL_BLACK : COL_WHITE, 1);

            if (g_games_mode && idx < g_game_count) {
                const InstalledGame *gm = &g_games[idx];
                char sub[96];
                if (gm->related_count > 0) {
                    snprintf(sub, sizeof(sub), "%s%s%s  |  +%d gamedata/cache",
                             gm->title_id[0] ? "[" : "", gm->title_id, gm->title_id[0] ? "] " : "",
                             gm->related_count);
                } else {
                    snprintf(sub, sizeof(sub), "%s%s%s%s",
                             gm->title_id[0] ? "[" : "", gm->title_id, gm->title_id[0] ? "]  " : "",
                             gm->category);
                }
                gfx_text_ttf(fx + 82, ry + 49, sub, 14.0f, is_cur ? COL_DARK_GRAY : COL_SILVER, 0);

                if (gm->size_known && gm->size > 0) {
                    char sz[32]; format_bytes_str(gm->size, sz, sizeof(sz));
                    gfx_text_right(fx + fw - (e->selected ? 74 : 38), ry + 36, sz, 17.0f,
                                   is_cur ? COL_BLACK : COL_LIGHT, 1);
                } else if (!gm->size_known) {
                    gfx_text_right(fx + fw - (e->selected ? 74 : 38), ry + 36, "...", 16.0f,
                                   is_cur ? COL_DARK_GRAY : COL_SILVER, 1);
                } else {
                    gfx_text_right(fx + fw - (e->selected ? 74 : 38), ry + 36, gm->category, 16.0f,
                                   is_cur ? COL_BLACK : COL_SILVER, 1);
                }
            } else if (g_saves_mode && idx < g_save_count) {
                const SavedataEntry *sd = &g_saves[idx];
                char sub[96];
                snprintf(sub, sizeof(sub), "[%s]  %.44s", sd->title_id[0] ? sd->title_id : "SAVE", sd->dir_name);
                gfx_text_ttf(fx + 82, ry + 49, sub, 14.0f, is_cur ? COL_DARK_GRAY : COL_SILVER, 0);
                gfx_text_right(fx + fw - (e->selected ? 74 : 38), ry + 36, "SAVE", 16.0f,
                               is_cur ? COL_BLACK : COL_SILVER, 1);
            } else {
                const char *sub_lbl = g_entry_titles[idx][0] ? e->name : get_ext_label(e);
                gfx_text_ttf(fx + 82, ry + 49, sub_lbl, 14.0f, is_cur ? COL_DARK_GRAY : COL_SILVER, 0);
                if (!e->is_dir || e->size > 0) {
                    char sz[32]; format_bytes_str(e->size, sz, sizeof(sz));
                    gfx_text_right(fx + fw - (e->selected ? 74 : 38), ry + 36, sz, 17.0f,
                                   is_cur ? COL_BLACK : COL_LIGHT, 1);
                }
            }

            if (e->selected) {
                gfx_circle(fx + fw - 46, ry + 30, 13, is_cur ? COL_BLACK : COL_WHITE);
                gfx_text_center(fx + fw - 46, ry + 35, "v", 15.0f, is_cur ? COL_WHITE : COL_BLACK, 1);
            }
        }

        if (g_entry_count > VISIBLE_ROWS) {
            int sb_x = fx + fw - 14, sb_y = list_y, sb_h = VISIBLE_ROWS * (row_h + 4) - 8;
            gfx_rounded_rect(sb_x, sb_y, 6, sb_h, 3, COL_PATH_BG, 0, 0);
            int th = (sb_h * VISIBLE_ROWS) / g_entry_count;
            if (th < 32) th = 32;
            int ms = g_entry_count - VISIBLE_ROWS;
            int ty = sb_y + ((sb_h - th) * g_entry_scroll) / (ms > 0 ? ms : 1);
            gfx_rounded_rect(sb_x, ty, 6, th, 3, COL_WHITE, 0, 0);
        }
    }

    if (sel_cnt > 0 || g_clip_count > 0 || g_toast[0] != '\0') {
        int by = fy + fh - 42;
        if (sel_cnt > 0) {
            uint64_t sel_b = calc_selected_bytes();
            char sb[24], sh[24], sr[24], line[160];
            format_bytes_str(sel_b, sb, sizeof(sb));
            format_bytes_str(g_hdd_free, sh, sizeof(sh));
            if (g_games_mode) {
                gfx_rounded_rect(fx + 16, by, fw - 32, 30, 15, COL_GREEN_BG, COL_GREEN, 1);
                if (sel_b > 0) {
                    format_bytes_str(g_hdd_free + sel_b, sr, sizeof(sr));
                    snprintf(line, sizeof(line), "Hapus: %d game (%s)  |  HDD0: %s  ->  Sisa setelah hapus: %s",
                             sel_cnt, sb, sh, sr);
                } else {
                    snprintf(line, sizeof(line), "Hapus: %d game  |  HDD0 Saat ini: %s", sel_cnt, sh);
                }
                gfx_text_ttf(fx + 32, by + 20, line, 14.0f, COL_WHITE, 1);
            } else {
                int over = (g_hdd_free > 0 && sel_b > g_hdd_free);
                char eta_s[24] = "";
                if (sel_b > 0) {
                    double est_mbps = (g_usb_hdr_state == 2 && g_usb_hdr_mbps > 1.0) ? g_usb_hdr_mbps : 15.0;
                    uint32_t est_sec = (uint32_t)(((double)sel_b / (1024.0 * 1024.0)) / est_mbps + 0.5);
                    if (est_sec < 1) est_sec = 1;
                    format_duration_str(est_sec, eta_s, sizeof(eta_s));
                }
                gfx_rounded_rect(fx + 16, by, fw - 32, 30, 15,
                                 over ? COL_RED_BG : (sel_b > 0 ? COL_GREEN_BG : COL_PATH_BG),
                                 over ? COL_RED : (sel_b > 0 ? COL_GREEN : COL_WHITE), 1);
                if (sel_b > 0 && over) {
                    format_bytes_str(sel_b - g_hdd_free, sr, sizeof(sr));
                    snprintf(line, sizeof(line), "PENUH! Dipilih: %d (%s)  |  HDD0: %s  |  Kurang: %s", sel_cnt, sb, sh, sr);
                } else if (sel_b > 0 && g_hdd_free > 0) {
                    format_bytes_str(g_hdd_free - sel_b, sr, sizeof(sr));
                    snprintf(line, sizeof(line), "Muat! %d (%s)  |  Sisa HDD0 nanti: %s  |  Est. Copy: ~%s", sel_cnt, sb, sr, eta_s);
                } else if (sel_b > 0) {
                    snprintf(line, sizeof(line), "Dipilih: %d (%s)  |  HDD0: %s  |  Est. Copy: ~%s", sel_cnt, sb, sh, eta_s);
                } else {
                    snprintf(line, sizeof(line), "Dipilih: %d item  |  HDD0 Saat ini: %s", sel_cnt, sh);
                }
                gfx_text_ttf(fx + 32, by + 20, line, 14.0f, COL_WHITE, 1);
            }
        } else {
            gfx_rounded_rect(fx + 16, by, fw - 32, 30, 15, COL_PATH_BG, COL_CARD_BDR, 1);
            if (g_toast[0] != '\0') {
                gfx_text_ttf(fx + 32, by + 20, g_toast, 14.0f, COL_WHITE, 1);
            } else {
                char cl[64];
                snprintf(cl, sizeof(cl), "%d to %s", g_clip_count, g_clip_is_cut ? "move" : "copy");
                gfx_text_ttf(fx + 32, by + 20, cl, 14.0f, COL_WHITE, 1);
                gfx_text_right(fx + fw - 32, by + 20, "Tekan Segitiga -> Paste here", 14.0f, COL_LIGHT, 1);
            }
        }
    }

    /* --- POPUP OPTIONS MENU --- */
    if (g_focus == 2) {
        int mx = right_edge - 396, my = 52, mw = 380, mh = 18 + MENU_COUNT * 28;
        gfx_rounded_rect(mx, my, mw, mh, 18, 0xF5101014, COL_WHITE, 2);
        for (int i = 0; i < MENU_COUNT; i++) {
            int iy = my + 9 + i * 28;
            const char *mlbl = MENU_ITEMS[i];
            if (g_games_mode) {
                if (i == 6) mlbl = "Copy Game (+Gamedata)";
                else if (i == 7) mlbl = "Cut Game (+Gamedata)";
            }
            if (i == g_menu_cur) {
                gfx_rounded_rect(mx + 14, iy, mw - 28, 25, 8, COL_WHITE, 0, 0);
                gfx_text_ttf(mx + 28, iy + 18, mlbl, 14.0f, COL_BLACK, 1);
            } else {
                uint32_t col = (i == 8 && (g_clip_count == 0 || g_games_mode || g_saves_mode)) ? COL_GRAY : COL_WHITE;
                gfx_text_ttf(mx + 28, iy + 18, mlbl, 14.0f, col, 1);
            }
        }
    }

    /* --- MODAL 3: CONFIRM INSTALL PACKAGE(S) --- */
    if (g_focus == 3) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 170);
        int ox = 310, oy = 190, ow = 660, oh = 310;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);
        gfx_text_center(ox + ow / 2, oy + 54, g_pkg_count > 1 ? "Instal Banyak Paket PKG?" : "Instal Paket PKG Ini?", 26.0f, COL_WHITE, 1);

        char fn[64];
        snprintf(fn, sizeof(fn), "%.48s", g_pkg_names[0]);
        gfx_text_center(ox + ow / 2, oy + 104, fn, 19.0f, COL_WHITE, 1);

        char sz[32], info[128];
        format_bytes_str(g_pkg_total_sz, sz, sizeof(sz));
        if (g_pkg_count > 1) snprintf(info, sizeof(info), "Instal langsung %d file PKG ke HDD0  |  Total: %s", g_pkg_count, sz);
        else                 snprintf(info, sizeof(info), "Instal langsung cepat ke HDD0  |  Total: %s", sz);
        gfx_text_center(ox + ow / 2, oy + 142, info, 16.0f, COL_SILVER, 0);
        gfx_text_center(ox + ow / 2, oy + 170, "Ekstrak langsung dalam aplikasi (~20 MB/dtk) + siapkan ikon XMB", 14.0f, 0xFF88D8FF, 0);

        /* Tombol Mulai Instal / Batal */
        gfx_rounded_rect(ox + 70,  oy + 214, 250, 50, 14, g_modal_btn == 0 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 195, oy + 246, "Mulai Instal", 19.0f, g_modal_btn == 0 ? COL_BLACK : COL_WHITE, 1);

        gfx_rounded_rect(ox + 350, oy + 214, 240, 50, 14, g_modal_btn == 1 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 470, oy + 246, "Batal", 19.0f, g_modal_btn == 1 ? COL_BLACK : COL_WHITE, 1);
    }

    /* --- MODAL 4: READY TO INSTALL (EXIT TO XMB / STAY HERE) --- */
    if (g_focus == 4) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 170);
        int ox = 310, oy = 190, ow = 660, oh = 310;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);
        gfx_circle(ox + ow / 2, oy + 58, 26, COL_WHITE);
        gfx_text_center(ox + ow / 2, oy + 68, "v", 28.0f, COL_BLACK, 1);

        gfx_text_center(ox + ow / 2, oy + 118, "Ready to install", 28.0f, COL_WHITE, 1);
        char msg[128];
        snprintf(msg, sizeof(msg), "%d PKG siap di XMB. Keluar ke XMB untuk instal otomatis.", g_pkg_count);
        gfx_text_center(ox + ow / 2, oy + 154, msg, 16.0f, COL_SILVER, 0);
        gfx_text_center(ox + ow / 2, oy + 178, "(Jika belum muncul, buka Package Manager atau restart PS3)", 14.0f, COL_GRAY, 0);

        gfx_rounded_rect(ox + 90,  oy + 218, 220, 50, 14, g_modal_btn == 0 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 200, oy + 250, "Exit to XMB", 19.0f, g_modal_btn == 0 ? COL_BLACK : COL_WHITE, 1);

        gfx_rounded_rect(ox + 350, oy + 218, 220, 50, 14, g_modal_btn == 1 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 460, oy + 250, "Stay here", 19.0f, g_modal_btn == 1 ? COL_BLACK : COL_WHITE, 1);
    }

    /* --- MODAL 5: ERROR POPUP --- */
    if (g_focus == 5) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 175);
        int ox = 290, oy = 220, ow = 700, oh = 240;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);
        gfx_text_center(ox + ow / 2, oy + 54, "Gagal Memproses", 26.0f, COL_WHITE, 1);
        gfx_text_center(ox + ow / 2, oy + 112, g_err_modal_msg, 17.0f, COL_SILVER, 0);
        gfx_rounded_rect(ox + 240, oy + 160, 220, 46, 14, COL_WHITE, 0, 0);
        gfx_text_center(ox + 350, oy + 190, "OK (X / O)", 18.0f, COL_BLACK, 1);
    }

    /* --- MODAL 6: RINGKASAN HASIL COPY (Game, Ukuran, Durasi per Game!) --- */
    if (g_focus == 6) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 180);
        int ox = 180, oy = 110, ow = 920, oh = 490;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);

        gfx_text_center(ox + ow / 2, oy + 48, "Copy Selesai!", 28.0f, COL_WHITE, 1);

        char tot_sz[32], tot_dur[32], sub_sum[160];
        format_bytes_str(g_copy_summary.total_bytes, tot_sz, sizeof(tot_sz));
        format_duration_str(g_copy_summary.total_sec, tot_dur, sizeof(tot_dur));
        if (g_copy_summary.total_tasks > 0 && g_copy_summary.verified_files == g_copy_summary.total_tasks) {
            snprintf(sub_sum, sizeof(sub_sum), "%d item  |  %s  |  %s (%.1f MB/s)  |  Terverifikasi Utuh (%d/%d file)",
                     g_copy_summary.count, tot_sz, tot_dur, g_copy_summary.avg_mbps,
                     g_copy_summary.verified_files, g_copy_summary.total_tasks);
            gfx_text_center(ox + ow / 2, oy + 80, sub_sum, 15.0f, COL_GREEN, 1);
        } else {
            snprintf(sub_sum, sizeof(sub_sum), "%d item  |  Total: %s  |  Waktu: %s  |  Rata-rata: %.1f MB/s",
                     g_copy_summary.count, tot_sz, tot_dur, g_copy_summary.avg_mbps);
            gfx_text_center(ox + ow / 2, oy + 80, sub_sum, 16.0f, COL_SILVER, 1);
        }

        /* Header tabel */
        gfx_rounded_rect(ox + 28, oy + 100, ow - 56, 32, 8, COL_DARK_GRAY, 0, 0);
        gfx_text_ttf(ox + 44, oy + 122, "Nama Game", 15.0f, COL_WHITE, 1);
        gfx_text_right(ox + ow - 170, oy + 122, "Ukuran", 15.0f, COL_WHITE, 1);
        gfx_text_right(ox + ow - 44,  oy + 122, "Waktu",  15.0f, COL_WHITE, 1);

        int max_show = g_copy_summary.count < 7 ? g_copy_summary.count : 7;
        for (int i = 0; i < max_show; i++) {
            const CopySummaryItem *si = &g_copy_summary.items[i];
            int ry = oy + 140 + i * 38;
            gfx_rounded_rect(ox + 28, ry, ow - 56, 34, 8, (i % 2 == 0) ? COL_ROW_BG : COL_ROW_ALT, 0, 0);

            char nm[64], ssz[32], sdur[32];
            if (si->merged_parts >= 2) snprintf(nm, sizeof(nm), "%.42s [Merge %dp]", si->name, si->merged_parts);
            else                       snprintf(nm, sizeof(nm), "%.48s", si->name);
            format_bytes_str(si->size_bytes, ssz, sizeof(ssz));
            format_duration_str(si->elapsed_sec, sdur, sizeof(sdur));

            gfx_text_ttf(ox + 44, ry + 23, nm, 15.0f, COL_WHITE, 1);
            gfx_text_right(ox + ow - 170, ry + 23, ssz, 15.0f, COL_LIGHT, 1);
            gfx_text_right(ox + ow - 44,  ry + 23, sdur, 15.0f, COL_SILVER, 1);
        }

        if (g_copy_summary.count > 7) {
            char more[64];
            snprintf(more, sizeof(more), "... dan %d file lainnya", g_copy_summary.count - 7);
            gfx_text_center(ox + ow / 2, oy + 418, more, 14.0f, COL_SILVER, 0);
        }

        if (g_last_copy_to_game) {
            gfx_rounded_rect(ox + ow / 2 - 245, oy + oh - 62, 220, 44, 12, g_modal_btn == 0 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
            gfx_text_center(ox + ow / 2 - 135, oy + oh - 34, "Tutup", 17.0f, g_modal_btn == 0 ? COL_BLACK : COL_WHITE, 1);

            gfx_rounded_rect(ox + ow / 2 + 25, oy + oh - 62, 220, 44, 12, g_modal_btn == 1 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
            gfx_text_center(ox + ow / 2 + 135, oy + oh - 34, "Rebuild Database", 17.0f, g_modal_btn == 1 ? COL_BLACK : COL_WHITE, 1);
        } else {
            gfx_rounded_rect(ox + ow / 2 - 110, oy + oh - 62, 220, 44, 12, COL_WHITE, 0, 0);
            gfx_text_center(ox + ow / 2, oy + oh - 34, "Tutup (X / O)", 17.0f, COL_BLACK, 1);
        }
    }

    /* --- MODAL 7: INFO EJECT USB AMAN --- */
    if (g_focus == 7) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 175);
        int ox = 290, oy = 210, ow = 700, oh = 260;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);
        gfx_circle(ox + ow / 2, oy + 54, 24, COL_WHITE);
        gfx_text_center(ox + ow / 2, oy + 63, "v", 24.0f, COL_BLACK, 1);
        gfx_text_center(ox + ow / 2, oy + 110, g_info_modal_title, 24.0f, COL_WHITE, 1);
        gfx_text_center(ox + ow / 2, oy + 148, g_info_modal_msg, 16.0f, COL_SILVER, 0);
        gfx_rounded_rect(ox + 240, oy + 184, 220, 46, 12, COL_WHITE, 0, 0);
        gfx_text_center(ox + 350, oy + 213, "OK (X / O)", 18.0f, COL_BLACK, 1);
    }

    /* --- MODAL 8: KONFIRMASI REBUILD DATABASE PS3 --- */
    if (g_focus == 8) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 180);
        int ox = 290, oy = 190, ow = 700, oh = 300;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);
        gfx_text_center(ox + ow / 2, oy + 54, "Rebuild Database PS3?", 26.0f, COL_WHITE, 1);
        gfx_text_center(ox + ow / 2, oy + 106, "PS3 akan restart otomatis untuk memunculkan game di XMB.", 17.0f, COL_LIGHT, 0);
        gfx_text_center(ox + ow / 2, oy + 138, "(USB NTFS otomatis di-eject aman sebelum restart)", 15.0f, COL_SILVER, 0);

        gfx_rounded_rect(ox + 90,  oy + 204, 240, 50, 14, g_modal_btn == 0 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 210, oy + 236, "Rebuild & Restart", 18.0f, g_modal_btn == 0 ? COL_BLACK : COL_WHITE, 1);

        gfx_rounded_rect(ox + 370, oy + 204, 240, 50, 14, g_modal_btn == 1 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 490, oy + 236, "Batal", 18.0f, g_modal_btn == 1 ? COL_BLACK : COL_WHITE, 1);
    }

    /* --- MODAL 9: KONFIRMASI HAPUS GAME TERPASANG + GAMEDATA / CACHE --- */
    if (g_focus == 9) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 180);
        int ox = 270, oy = 185, ow = 740, oh = 310;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);
        gfx_text_center(ox + ow / 2, oy + 54, "Hapus Game + Gamedata/Cache?", 26.0f, COL_WHITE, 1);

        char l1[96], l2[128];
        if (g_del_game_count == 1) snprintf(l1, sizeof(l1), "%.52s", g_del_first_title);
        else                       snprintf(l1, sizeof(l1), "%d game dipilih untuk dihapus permanen", g_del_game_count);
        gfx_text_center(ox + ow / 2, oy + 106, l1, 19.0f, COL_WHITE, 1);

        if (g_del_cache_count > 0) {
            snprintf(l2, sizeof(l2), "Otomatis menghapus +%d folder gamedata/cache terkait (%d item total).",
                     g_del_cache_count, g_del_path_count);
        } else {
            snprintf(l2, sizeof(l2), "Total %d item game akan dihapus permanen dari /dev_hdd0.", g_del_path_count);
        }
        gfx_text_center(ox + ow / 2, oy + 140, l2, 16.0f, COL_SILVER, 0);
        if (g_del_total_bytes > 0) {
            char s_freed[24], s_after[24], l3[128];
            format_bytes_str(g_del_total_bytes, s_freed, sizeof(s_freed));
            format_bytes_str(g_hdd_free + g_del_total_bytes, s_after, sizeof(s_after));
            snprintf(l3, sizeof(l3), "Ruang dibebaskan: %s  |  Sisa HDD0 nanti: %s", s_freed, s_after);
            gfx_text_center(ox + ow / 2, oy + 172, l3, 16.5f, COL_GREEN, 1);
        }

        gfx_rounded_rect(ox + 100, oy + 214, 240, 50, 14, g_modal_btn == 0 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 220, oy + 246, "Hapus Permanen", 18.0f, g_modal_btn == 0 ? COL_BLACK : COL_WHITE, 1);

        gfx_rounded_rect(ox + 400, oy + 214, 240, 50, 14, g_modal_btn == 1 ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
        gfx_text_center(ox + 520, oy + 246, "Batal", 18.0f, g_modal_btn == 1 ? COL_BLACK : COL_WHITE, 1);
    }

    /* --- MODAL 10: KESEHATAN HARDISK INTERNAL PS3 (SMART + SPEED TEST) --- */
    if (g_focus == 10) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 185);
        int ox = 140, oy = 70, ow = 1000, oh = 568;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);

        gfx_text_ttf(ox + 34, oy + 46, "Laporan Cek Kesehatan PS3 & Hardisk", 25.0f, COL_WHITE, 1);
        char sys_rep[96];
        if (g_sysinfo.fan_pct > 0) {
            snprintf(sys_rep, sizeof(sys_rep), "CPU: %dC  |  RSX: %dC  |  FAN: %d%%  |  %s",
                     g_sysinfo.cpu_c, g_sysinfo.rsx_c, g_sysinfo.fan_pct, g_hdd_health.diag_code);
        } else {
            snprintf(sys_rep, sizeof(sys_rep), "CPU: %dC  |  RSX: %dC  |  %s",
                     g_sysinfo.cpu_c, g_sysinfo.rsx_c, g_hdd_health.diag_code);
        }
        gfx_text_right(ox + ow - 34, oy + 44, sys_rep, 14.0f, COL_LIGHT, 1);

        uint32_t st_col = COL_SILVER;
        uint32_t st_bg  = COL_DARK_GRAY;
        if (g_hdd_health.status == HDD_STATUS_OK)        { st_col = COL_GREEN;  st_bg = COL_GREEN_BG; }
        else if (g_hdd_health.status == HDD_STATUS_WARN) { st_col = COL_YELLOW; st_bg = COL_YELLOW_BG; }
        else if (g_hdd_health.status == HDD_STATUS_FAIL) { st_col = COL_RED;    st_bg = COL_RED_BG; }

        /* Kartu Ringkasan Kesehatan Utama */
        gfx_rounded_rect(ox + 32, oy + 64, ow - 64, 96, 14, st_bg, st_col, 2);
        char pct_str[24];
        if (g_hdd_health.health_pct >= 0) snprintf(pct_str, sizeof(pct_str), "%d%%", g_hdd_health.health_pct);
        else                              snprintf(pct_str, sizeof(pct_str), "N/A");
        gfx_text_ttf(ox + 54, oy + 124, pct_str, 44.0f, st_col, 1);

        gfx_text_ttf(ox + 190, oy + 96, g_hdd_health.status_label, 22.0f, st_col, 1);
        char drv_line[160], cap_str[32] = "-";
        if (g_hdd_health.capacity_bytes > 0) format_bytes_str(g_hdd_health.capacity_bytes, cap_str, sizeof(cap_str));
        snprintf(drv_line, sizeof(drv_line), "Model: %.36s  |  Tipe: %s  |  Kapasitas: %s",
                 g_hdd_health.model[0] ? g_hdd_health.model : "PS3 Internal Drive",
                 g_hdd_health.is_ssd ? "SSD" : "HDD", cap_str);
        gfx_text_ttf(ox + 190, oy + 124, drv_line, 15.0f, COL_WHITE, 1);

        char tmp_poh[128], poh_s[48];
        if (g_hdd_health.power_on_hours != UINT64_MAX) {
            snprintf(poh_s, sizeof(poh_s), "%llu jam (~%llu hari)",
                     (unsigned long long)g_hdd_health.power_on_hours,
                     (unsigned long long)(g_hdd_health.power_on_hours / 24ULL));
        } else {
            snprintf(poh_s, sizeof(poh_s), "-");
        }
        if (g_hdd_health.temp_c >= 0) {
            snprintf(tmp_poh, sizeof(tmp_poh), "Suhu Drive: %d C  |  Jam Pakai: %s  |  Serial: %s",
                     g_hdd_health.temp_c, poh_s, g_hdd_health.serial_masked[0] ? g_hdd_health.serial_masked : "-");
        } else {
            snprintf(tmp_poh, sizeof(tmp_poh), "Suhu Drive: -  |  Jam Pakai: %s  |  Serial: %s",
                     poh_s, g_hdd_health.serial_masked[0] ? g_hdd_health.serial_masked : "-");
        }
        gfx_text_ttf(ox + 190, oy + 148, tmp_poh, 14.0f, COL_LIGHT, 0);

        /* Grid 2 Kolom Atribut SMART Kritis */
        int gx1 = ox + 32, gx2 = ox + ow / 2 + 10, gw = ow / 2 - 42, gy = oy + 176;
        struct { const char *name; uint64_t val; int warn_if_nz; } rows[6] = {
            { "Reallocated Sectors (ID 5)",    g_hdd_health.reallocated_sectors,   1 },
            { "Pending Sectors (ID 197)",      g_hdd_health.pending_sectors,       1 },
            { "Offline Uncorrectable (ID 198)",g_hdd_health.offline_uncorrectable, 1 },
            { "Uncorrectable Errors (ID 187)", g_hdd_health.uncorrectable_errors,  1 },
            { "Spin Retry Count (ID 10)",      g_hdd_health.spin_retry_count,      1 },
            { "UDMA CRC Error (ID 199)",       g_hdd_health.crc_errors,            1 }
        };
        for (int i = 0; i < 6; i++) {
            int col_x = (i < 3) ? gx1 : gx2;
            int row_y = gy + (i % 3) * 44;
            int bad = (g_hdd_health.smart_ok && rows[i].warn_if_nz && rows[i].val > 0);
            gfx_rounded_rect(col_x, row_y, gw, 38, 10, bad ? COL_RED_BG : COL_ROW_BG, bad ? COL_RED : COL_CARD_BDR, 1);
            gfx_text_ttf(col_x + 16, row_y + 24, rows[i].name, 15.0f, COL_LIGHT, 0);
            char vbuf[32];
            if (g_hdd_health.smart_ok) snprintf(vbuf, sizeof(vbuf), "%llu", (unsigned long long)rows[i].val);
            else                       snprintf(vbuf, sizeof(vbuf), "-");
            gfx_text_right(col_x + gw - 16, row_y + 24, vbuf, 16.0f, bad ? COL_RED : COL_WHITE, 1);
        }

        /* Diagnosis untuk Pelanggan + Ringkasan SYSCON PS3 */
        int dy = oy + 320;
        gfx_rounded_rect(ox + 32, dy, ow - 64, 58, 12, COL_PATH_BG, COL_CARD_BDR, 1);
        gfx_text_ttf(ox + 48, dy + 23, "Analisa Kondisi Hardisk:", 13.5f, COL_SILVER, 1);
        if (g_sysinfo.syscon_ok) {
            uint32_t up_now = (g_start_ms > 0) ? (uint32_t)((now_ms() - g_start_ms) / 1000ULL) : 0;
            uint64_t tot_sec = (uint64_t)g_sysinfo.total_runtime_sec + (uint64_t)up_now;
            char sc_rep[96];
            snprintf(sc_rep, sizeof(sc_rep), "Total Nyala PS3: %u hari %u jam  |  Mati Paksa: %ux (ON:%u / OFF:%u)",
                     (uint32_t)(tot_sec / 86400ULL), (uint32_t)((tot_sec % 86400ULL) / 3600ULL),
                     g_sysinfo.improper_shutdowns, g_sysinfo.bringup_count, g_sysinfo.shutdown_count);
            uint32_t sc_col = (g_sysinfo.improper_shutdowns >= 25) ? COL_YELLOW : COL_LIGHT;
            gfx_text_right(ox + ow - 48, dy + 23, sc_rep, 13.5f, sc_col, 1);
        }
        gfx_text_ttf(ox + 48, dy + 45, g_hdd_health.note, 15.5f, COL_WHITE, 1);

        /* Box Tes Kecepatan HDD Internal */
        int sy_b = oy + 392;
        gfx_rounded_rect(ox + 32, sy_b, ow - 64, 92, 12, COL_ROW_BG, COL_CARD_BDR, 1);
        gfx_text_ttf(ox + 48, sy_b + 26, "Tes Kecepatan HDD Internal (32 MB Write & Read)", 16.0f, COL_WHITE, 1);
        if (g_hdd_health.has_speed) {
            char sp_line[128];
            snprintf(sp_line, sizeof(sp_line), "Write: %.1f MB/s    |    Read: %.1f MB/s",
                     g_hdd_health.write_mbps, g_hdd_health.read_mbps);
            uint32_t sp_col = COL_RED;
            if (g_hdd_health.write_mbps >= 18.0 && g_hdd_health.read_mbps >= 25.0)      sp_col = COL_GREEN;
            else if (g_hdd_health.write_mbps >= 10.0 && g_hdd_health.read_mbps >= 15.0) sp_col = COL_YELLOW;
            gfx_text_ttf(ox + 48, sy_b + 54, sp_line, 19.0f, sp_col, 1);
            gfx_text_ttf(ox + 48, sy_b + 78, g_hdd_health.speed_verdict, 14.5f, COL_LIGHT, 0);
        } else {
            gfx_text_ttf(ox + 48, sy_b + 56, "Belum diuji. Tekan KOTAK untuk mengukur kecepatan baca/tulis HDD internal PS3.", 15.0f, COL_SILVER, 0);
            gfx_text_ttf(ox + 48, sy_b + 78, "(Aman: menulis file uji 32 MB sementara di /dev_hdd0/tmp lalu langsung dihapus)", 13.5f, COL_GRAY, 0);
        }

        /* Footer Tombol Modal 10 */
        int fy_b = oy + oh - 54;
        gfx_ps_btn(ox + 54,  fy_b + 16, 12, PS_BTN_CROSS,  COL_WHITE,     COL_BLACK);
        gfx_text_ttf(ox + 74,  fy_b + 22, "Refresh SMART", 16.0f, COL_WHITE, 1);

        gfx_ps_btn(ox + 260, fy_b + 16, 12, PS_BTN_SQUARE, COL_WHITE,     COL_BLACK);
        gfx_text_ttf(ox + 280, fy_b + 22, "Tes Kecepatan HDD (32 MB)", 16.0f, COL_WHITE, 1);

        if (g_hdd_health.frozen_skipped) {
            gfx_ps_btn(ox + 570, fy_b + 16, 12, PS_BTN_TRIANGLE, COL_DARK_GRAY, COL_WHITE);
            gfx_text_ttf(ox + 590, fy_b + 22, "Reset Proteksi", 16.0f, COL_SILVER, 1);
        }

        gfx_ps_btn(ox + ow - 130, fy_b + 16, 12, PS_BTN_CIRCLE, COL_DARK_GRAY, COL_WHITE);
        gfx_text_ttf(ox + ow - 110, fy_b + 22, "Tutup", 16.0f, COL_LIGHT, 1);
    }

    /* --- MODAL 11: PILIH DRIVE USB (UNTUK TES KECEPATAN / EJECT SATUAN & SEMUA) --- */
    if (g_focus == 11) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 180);
        int ox = 240, oy = 120, ow = 800, oh = 470;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);

        const char *m_title = (g_usb_pick_mode == USB_PICK_EJECT)
            ? "Pilih USB yang Ingin Di-Eject"
            : "Pilih USB untuk Tes Kecepatan";
        const char *m_sub = (g_usb_pick_mode == USB_PICK_EJECT)
            ? "Mendukung semua tipe hardisk (NTFS, EXT, dan FAT32)"
            : "Pastikan kecepatan USB maksimal sebelum mulai copy game";
        gfx_text_center(ox + ow / 2, oy + 46, m_title, 25.0f, COL_WHITE, 1);
        gfx_text_center(ox + ow / 2, oy + 76, m_sub, 15.0f, COL_SILVER, 0);

        int max_show = g_usb_pick_count < 6 ? g_usb_pick_count : 6;
        for (int i = 0; i < max_show; i++) {
            const UsbPickItem *it = &g_usb_pick[i];
            int ry = oy + 100 + i * 50;
            int sel = (i == g_usb_pick_cur);
            gfx_rounded_rect(ox + 32, ry, ow - 64, 42, 12,
                             sel ? COL_WHITE : COL_ROW_BG,
                             sel ? COL_WHITE : COL_CARD_BDR, 1);

            gfx_draw_icon(ox + 48, ry + 10, 22, ICON_USB, NULL, sel);
            gfx_text_ttf(ox + 82, ry + 27, it->label, 17.0f, sel ? COL_BLACK : COL_WHITE, 1);

            if (!it->is_all && it->free_bytes > 0) {
                char fstr[32], ftxt[64];
                format_bytes_str(it->free_bytes, fstr, sizeof(fstr));
                snprintf(ftxt, sizeof(ftxt), "Sisa: %s", fstr);
                gfx_text_right(ox + ow - 128, ry + 27, ftxt, 14.5f, sel ? COL_DARK_GRAY : COL_SILVER, 0);
            }
            gfx_tag_pill(ox + ow - 114, ry + 9, 68, 24,
                         sel ? COL_BLACK : COL_DARK_GRAY,
                         sel ? COL_WHITE : COL_LIGHT,
                         it->tag);
        }

        int fy_p = oy + oh - 48;
        gfx_ps_btn(ox + ow / 2 - 150, fy_p + 12, 12, PS_BTN_CROSS, COL_WHITE, COL_BLACK);
        gfx_text_ttf(ox + ow / 2 - 130, fy_p + 18,
                     (g_usb_pick_mode == USB_PICK_EJECT) ? "Eject USB" : "Mulai Tes", 16.0f, COL_WHITE, 1);

        gfx_ps_btn(ox + ow / 2 + 40, fy_p + 12, 12, PS_BTN_CIRCLE, COL_DARK_GRAY, COL_WHITE);
        gfx_text_ttf(ox + ow / 2 + 60, fy_p + 18, "Batal", 16.0f, COL_LIGHT, 1);
    }

    /* --- MODAL 12: HASIL TES KECEPATAN USB --- */
    if (g_focus == 12) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 185);
        int ox = 200, oy = 125, ow = 880, oh = 450;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);

        char hdr[96];
        snprintf(hdr, sizeof(hdr), "Hasil Tes Kecepatan USB  —  %s [%s]",
                 g_usb_speed.device_label, g_usb_speed.device_tag);
        gfx_text_center(ox + ow / 2, oy + 48, hdr, 22.0f, COL_WHITE, 1);

        uint32_t ucol = COL_RED, ubg = COL_RED_BG;
        if (g_usb_speed.rating == USB_SPEED_OPTIMAL)     { ucol = COL_GREEN;  ubg = COL_GREEN_BG; }
        else if (g_usb_speed.rating == USB_SPEED_NORMAL) { ucol = COL_YELLOW; ubg = COL_YELLOW_BG; }

        gfx_rounded_rect(ox + 36, oy + 76, ow - 72, 148, 16, ubg, ucol, 2);

        char spd_big[48];
        snprintf(spd_big, sizeof(spd_big), "%.1f MB/s", g_usb_speed.read_mbps);
        gfx_text_center(ox + ow / 2, oy + 140, spd_big, 48.0f, ucol, 1);
        gfx_text_center(ox + ow / 2, oy + 178, g_usb_speed.verdict_title, 20.0f, COL_WHITE, 1);

        int bar_pct = (int)((g_usb_speed.read_mbps / 30.0) * 100.0);
        if (bar_pct < 3) bar_pct = 3;
        if (bar_pct > 100) bar_pct = 100;
        gfx_progress_bar(ox + 80, oy + 194, ow - 160, 14, bar_pct, ucol);

        /* Detail & Rekomendasi */
        gfx_rounded_rect(ox + 36, oy + 242, ow - 72, 114, 12, COL_ROW_BG, COL_CARD_BDR, 1);
        char det1[160], det2[160], sz_t[32];
        format_bytes_str(g_usb_speed.tested_bytes, sz_t, sizeof(sz_t));
        if (g_usb_speed.used_temp_write) {
            snprintf(det1, sizeof(det1), "Metode: Write %.1f MB/s  |  Read %.1f MB/s  (%s)",
                     g_usb_speed.write_mbps, g_usb_speed.read_mbps, sz_t);
        } else {
            snprintf(det1, sizeof(det1), "Metode: Read-Only %s  |  Sampel: %.44s", sz_t, g_usb_speed.test_file);
        }
        snprintf(det2, sizeof(det2), "Acuan USB 2.0 PS3:  >= 15 MB/s Optimal  |  8-15 MB/s Cukup  |  < 8 MB/s Longgar/Lambat");
        gfx_text_ttf(ox + 54, oy + 272, g_usb_speed.verdict_desc, 15.5f, COL_WHITE, 1);
        gfx_text_ttf(ox + 54, oy + 306, det1, 14.5f, COL_LIGHT, 0);
        gfx_text_ttf(ox + 54, oy + 334, det2, 13.5f, COL_SILVER, 0);

        int fy_u = oy + oh - 54;
        gfx_ps_btn(ox + 90,  fy_u + 16, 12, PS_BTN_CROSS,    COL_WHITE,     COL_BLACK);
        gfx_text_ttf(ox + 110, fy_u + 22, "Tes Ulang", 16.0f, COL_WHITE, 1);

        gfx_ps_btn(ox + 280, fy_u + 16, 12, PS_BTN_TRIANGLE, COL_DARK_GRAY, COL_WHITE);
        gfx_text_ttf(ox + 300, fy_u + 22, "Pilih USB Lain", 16.0f, COL_LIGHT, 1);

        gfx_ps_btn(ox + ow - 140, fy_u + 16, 12, PS_BTN_CIRCLE, COL_DARK_GRAY, COL_WHITE);
        gfx_text_ttf(ox + ow - 120, fy_u + 22, "Tutup", 16.0f, COL_LIGHT, 1);
    }

    /* --- MODAL 13: PEMBERSIH SAMPAH & GAMEDATA YATIM --- */
    if (g_focus == 13) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 185);
        int ox = 160, oy = 84, ow = 960, oh = 540;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E0E12, COL_WHITE, 2);

        gfx_text_ttf(ox + 34, oy + 46, "Bersihkan Sampah & Gamedata Yatim", 25.0f, COL_WHITE, 1);

        uint64_t j_sel_sz = 0;
        int j_sel_cnt = 0;
        for (int i = 0; i < g_junk_count; i++) {
            if (g_junk_items[i].selected) {
                j_sel_cnt++;
                j_sel_sz += g_junk_items[i].size;
            }
        }
        char j_sz_s[32], j_hdr[96];
        format_bytes_str(j_sel_sz, j_sz_s, sizeof(j_sz_s));
        snprintf(j_hdr, sizeof(j_hdr), "Dipilih: %d/%d  |  Ruang dibebaskan: %s", j_sel_cnt, g_junk_count, j_sz_s);
        gfx_text_right(ox + ow - 34, oy + 44, j_hdr, 15.0f, COL_GREEN, 1);
        gfx_text_ttf(ox + 34, oy + 72, "Aman: hanya sisa .PKG, file .tmp, & Gamedata (GD) yatim tanpa game utamanya.", 14.0f, COL_SILVER, 0);

        int j_vis = 7;
        for (int i = 0; i < j_vis; i++) {
            int idx = g_junk_scroll + i;
            if (idx >= g_junk_count) break;
            const JunkItem *ji = &g_junk_items[idx];
            int ry = oy + 92 + i * 50;
            int is_c = (idx == g_junk_cur);
            gfx_rounded_rect(ox + 30, ry, ow - 60, 44, 10,
                             is_c ? COL_WHITE : (ji->selected ? COL_ROW_SEL : COL_ROW_BG),
                             is_c ? COL_WHITE : (ji->selected ? COL_GREEN : COL_CARD_BDR), 1);

            gfx_circle(ox + 54, ry + 22, 11, ji->selected ? (is_c ? COL_BLACK : COL_GREEN) : COL_DARK_GRAY);
            if (ji->selected) gfx_text_center(ox + 54, ry + 27, "v", 13.0f, COL_WHITE, 1);

            char jlbl[72];
            snprintf(jlbl, sizeof(jlbl), "%.48s", ji->label);
            gfx_text_ttf(ox + 78, ry + 27, jlbl, 16.0f, is_c ? COL_BLACK : COL_WHITE, 1);

            char jsz[24];
            format_bytes_str(ji->size, jsz, sizeof(jsz));
            gfx_text_right(ox + ow - 176, ry + 27, jsz, 15.5f, is_c ? COL_BLACK : COL_LIGHT, 1);

            gfx_tag_pill(ox + ow - 162, ry + 10, 122, 24,
                         is_c ? COL_BLACK : COL_DARK_GRAY,
                         is_c ? COL_WHITE : COL_LIGHT,
                         ji->tag);
        }

        int fy_j = oy + oh - 52;
        gfx_ps_btn(ox + 54,  fy_j + 14, 12, PS_BTN_CROSS,  COL_WHITE,     COL_BLACK);
        gfx_text_ttf(ox + 74,  fy_j + 20, "Bersihkan Dipilih", 16.0f, COL_WHITE, 1);

        gfx_ps_btn(ox + 280, fy_j + 14, 12, PS_BTN_SQUARE, COL_DARK_GRAY, COL_WHITE);
        gfx_text_ttf(ox + 300, fy_j + 20, "Pilih / Batal", 16.0f, COL_LIGHT, 1);

        gfx_ps_btn(ox + ow - 130, fy_j + 14, 12, PS_BTN_CIRCLE, COL_DARK_GRAY, COL_WHITE);
        gfx_text_ttf(ox + ow - 110, fy_j + 20, "Tutup", 16.0f, COL_LIGHT, 1);
    }

    /* --- MODAL 15: DELETE GAME COMPLETE POP-UP (SMART XMB CLEAN) --- */
    if (g_focus == 15) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 180);
        int ox = 200, oy = 165, ow = 880, oh = 390;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E1422, COL_WHITE, 2);

        gfx_text_ttf(ox + 36, oy + 54, "Penghapusan Game Selesai!", 28.0f, 0xFF4ADE80, 1);

        char sz_str[32], sub_str[160];
        if (g_del_done_bytes > 0) {
            format_bytes_str(g_del_done_bytes, sz_str, sizeof(sz_str));
            snprintf(sub_str, sizeof(sub_str), "%d game diproses  |  Kapasitas dibebaskan: %s",
                     g_del_done_game_count, sz_str);
        } else {
            snprintf(sub_str, sizeof(sub_str), "%d game berhasil diproses (%.48s)",
                     g_del_done_game_count, g_del_done_first_title);
        }
        gfx_text_ttf(ox + 36, oy + 90, sub_str, 17.0f, 0xFF93C5FD, 1);

        gfx_rounded_rect(ox + 32, oy + 114, ow - 64, 152, 12, 0xFF162036, 0xFF2B3A5A, 1);
        if (g_del_done_xmb_count > 0) {
            gfx_text_ttf(ox + 50, oy + 148, "Mode Hapus Cepat XMB Aktif (Tanpa Rebuild Database):", 16.5f, 0xFFFACC15, 1);
            gfx_text_ttf(ox + 50, oy + 178, "- Seluruh file berat game (USRDIR) sudah dihapus penuh.", 15.5f, COL_WHITE, 0);
            gfx_text_ttf(ox + 50, oy + 206, "- Ikon game otomatis berubah jadi MERAH (SUDAH DIHAPUS) agar mudah dicari.", 15.5f, 0xFFF87171, 1);
            gfx_text_ttf(ox + 50, oy + 236, "- Pilih 'Keluar ke XMB', lalu tekan SEGITIGA -> Delete di ikon game (~1 dtk).", 15.5f, 0xFF4ADE80, 1);
        } else {
            gfx_text_ttf(ox + 50, oy + 158, "File game ISO / Folder sudah dihapus permanen dari HDD.", 16.5f, COL_WHITE, 1);
            gfx_text_ttf(ox + 50, oy + 194, "Jika game masih tampil di daftar webMAN Games,", 15.5f, COL_SILVER, 0);
            gfx_text_ttf(ox + 50, oy + 222, "keluar ke XMB lalu jalankan Refresh webMAN Games (~2 dtk).", 15.5f, 0xFF93C5FD, 1);
        }

        const char *m15_btns[2] = { "Tutup (OK)", "Keluar ke XMB" };
        int bw = 270, bh = 52, gap = 36;
        int bx0 = ox + (ow - (bw * 2 + gap)) / 2;
        int by0 = oy + oh - 84;
        for (int b = 0; b < 2; b++) {
            int sel = (g_modal_btn == b);
            uint32_t bg = sel ? COL_WHITE : 0xFF1A253D;
            uint32_t bd = sel ? COL_WHITE : 0xFF33476E;
            uint32_t fg = sel ? COL_BLACK : COL_WHITE;
            gfx_rounded_rect(bx0 + b * (bw + gap), by0, bw, bh, 12, bg, bd, sel ? 2 : 1);
            gfx_text_center(bx0 + b * (bw + gap) + bw / 2, by0 + 33, m15_btns[b], 18.0f, fg, 1);
        }
    }

    /* --- MODAL 14: DIRECT PKG INSTALL RESULT SUMMARY --- */
    if (g_focus == 14) {
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 180);
        int ox = 150, oy = 104, ow = 980, oh = 516;
        gfx_rounded_rect(ox, oy, ow, oh, 20, 0xFF0E1422, COL_WHITE, 2);

        char hdr[96];
        snprintf(hdr, sizeof(hdr), "Selesai: %d game berhasil, %d gagal", g_pkg_summary.ok_count, g_pkg_summary.fail_count);
        gfx_text_ttf(ox + 34, oy + 50, hdr, 27.0f, g_pkg_summary.fail_count == 0 ? 0xFF4ADE80 : 0xFFFACC15, 1);

        char tot_sz[32], tot_tm[32], avg_str[128];
        format_bytes_str(g_pkg_summary.total_bytes, tot_sz, sizeof(tot_sz));
        format_duration_str(g_pkg_summary.total_sec, tot_tm, sizeof(tot_tm));
        snprintf(avg_str, sizeof(avg_str), "Rata-rata %.1f MB/dtk  |  Total: %s  |  Waktu: %s",
                 g_pkg_summary.avg_mbps, tot_sz, tot_tm);
        gfx_text_ttf(ox + 34, oy + 80, avg_str, 16.0f, 0xFF93C5FD, 1);

        /* Header kolom tabel ringkasan game */
        gfx_rounded_rect(ox + 30, oy + 96, ow - 60, 28, 8, COL_DARK_GRAY, 0, 0);
        gfx_text_ttf(ox + 44, oy + 115, "Nama Game", 14.5f, COL_WHITE, 1);
        gfx_text_right(ox + ow - 170, oy + 115, "Ukuran", 14.5f, COL_WHITE, 1);
        gfx_text_right(ox + ow - 44,  oy + 115, "Waktu",  14.5f, COL_WHITE, 1);

        /* Daftar hasil per game (multi-part sudah digabung jadi 1 game, maksimal 6 baris tampil, bisa scroll UP/DOWN) */
        int vis = 6;
        int ly_p = oy + 130;
        for (int r = 0; r < vis && (g_pkg_res_scroll + r) < g_pkg_summary.count; r++) {
            const PkgInstallResultItem *it = &g_pkg_summary.items[g_pkg_res_scroll + r];
            int ry = ly_p + r * 38;
            gfx_rounded_rect(ox + 30, ry, ow - 60, 34, 8, 0xFF162036, 0xFF2B3A5A, 1);
            char nm[80], isz[32], idur[32];
            if (it->parts_count > 1) snprintf(nm, sizeof(nm), "%.46s [%d part]", it->name, it->parts_count);
            else                     snprintf(nm, sizeof(nm), "%.56s", it->name);
            format_bytes_str(it->size_bytes, isz, sizeof(isz));
            format_duration_str(it->elapsed_sec, idur, sizeof(idur));
            gfx_text_ttf(ox + 44, ry + 23, nm, 15.0f, COL_WHITE, 1);
            if (it->ok) {
                gfx_text_right(ox + ow - 170, ry + 23, isz,  15.0f, COL_LIGHT, 1);
                gfx_text_right(ox + ow - 44,  ry + 23, idur, 15.0f, 0xFF4ADE80, 1);
            } else {
                char em[64];
                snprintf(em, sizeof(em), "Gagal: %.40s", it->err_msg[0] ? it->err_msg : "Error");
                gfx_text_right(ox + ow - 44, ry + 23, em, 14.0f, 0xFFF87171, 1);
            }
        }
        if (g_pkg_summary.count > vis) {
            char sc_hint[64];
            snprintf(sc_hint, sizeof(sc_hint), "Menampilkan %d-%d dari %d (Atas/Bawah untuk scroll)",
                     g_pkg_res_scroll + 1,
                     (g_pkg_res_scroll + vis < g_pkg_summary.count) ? (g_pkg_res_scroll + vis) : g_pkg_summary.count,
                     g_pkg_summary.count);
            gfx_text_center(ox + ow / 2, oy + 374, sc_hint, 13.5f, COL_SILVER, 0);
        }

        char note[144];
        if (g_pkg_summary.micro_queued > 0) {
            snprintf(note, sizeof(note), "Auto-install %d ikon XMB siap! Pilih 'Keluar ke XMB' agar ikon otomatis terpasang (1 dtk).",
                     g_pkg_summary.micro_queued);
        } else {
            snprintf(note, sizeof(note), "Instalasi selesai! Keluar ke XMB atau pilih Rebuild Database jika ikon belum muncul.");
        }
        gfx_text_center(ox + ow / 2, oy + 404, note, 14.5f, COL_SILVER, 0);

        /* 3 tombol aksi: Tutup (OK) | Keluar ke XMB | Rebuild Database */
        int bw = 270, gap = 24, bx0 = ox + (ow - (bw * 3 + gap * 2)) / 2, by = oy + 434;
        const char *blbls[3] = { "Tutup (OK)", "Keluar ke XMB", "Rebuild Database" };
        for (int b = 0; b < 3; b++) {
            int bx = bx0 + b * (bw + gap);
            int sel = (g_modal_btn == b);
            gfx_rounded_rect(bx, by, bw, 48, 12, sel ? COL_WHITE : COL_DARK_GRAY, COL_WHITE, 1);
            gfx_text_center(bx + bw / 2, by + 31, blbls[b], 17.5f, sel ? COL_BLACK : COL_WHITE, 1);
        }
    }

    /* --- BOTTOM LEGEND --- */
    int ly = 666;
    const char *x_lbl = g_games_mode ? "Hapus" : (g_saves_mode ? "Resign" : ((g_entry_count > 0 && has_ext(g_entries[g_entry_cur].name, ".pkg")) ? "Instal" : "Buka"));
    gfx_ps_btn(PAD_X + 12,  ly + 6, 11, PS_BTN_CROSS,    COL_WHITE,     COL_BLACK); gfx_text_ttf(PAD_X + 28,  ly + 11, x_lbl,      13.5f, COL_LIGHT, 1);
    gfx_ps_btn(PAD_X + 94,  ly + 6, 11, PS_BTN_CIRCLE,   COL_DARK_GRAY, COL_WHITE); gfx_text_ttf(PAD_X + 110, ly + 11, "Kembali",  13.5f, COL_LIGHT, 1);
    gfx_ps_btn(PAD_X + 192, ly + 6, 11, PS_BTN_SQUARE,   COL_DARK_GRAY, COL_WHITE); gfx_text_ttf(PAD_X + 208, ly + 11, "Tandai",   13.5f, COL_LIGHT, 1);
    gfx_ps_btn(PAD_X + 278, ly + 6, 11, PS_BTN_TRIANGLE, COL_DARK_GRAY, COL_WHITE); gfx_text_ttf(PAD_X + 294, ly + 11, "Pilihan",  13.5f, COL_LIGHT, 1);
    gfx_tag_pill(PAD_X + 368, ly - 5, 56, 22, COL_DARK_GRAY, COL_WHITE, "< / >");  gfx_text_ttf(PAD_X + 430, ly + 11, "Panel",    13.5f, COL_LIGHT, 1);
    gfx_tag_pill(PAD_X + 486, ly - 5, 36, 22, COL_DARK_GRAY, COL_WHITE, "R1");     gfx_text_ttf(PAD_X + 528, ly + 11, "Cek HDD",  13.5f, COL_LIGHT, 1);
    gfx_tag_pill(PAD_X + 608, ly - 5, 36, 22, COL_DARK_GRAY, COL_WHITE, "L2");     gfx_text_ttf(PAD_X + 650, ly + 11, "Scroll Cepat", 13.5f, COL_LIGHT, 1);
    gfx_tag_pill(PAD_X + 754, ly - 5, 36, 22, COL_DARK_GRAY, COL_WHITE, "R2");     gfx_text_ttf(PAD_X + 796, ly + 11, "Urutkan",  13.5f, COL_LIGHT, 1);
    gfx_tag_pill(PAD_X + 872, ly - 5, 66, 22, COL_WHITE,     COL_BLACK, "SELECT"); gfx_text_ttf(PAD_X + 944, ly + 11, "Refresh",  13.5f, COL_WHITE, 1);
    gfx_tag_pill(PAD_X + 1020, ly - 5, 56, 22, COL_DARK_GRAY, COL_WHITE, "START"); gfx_text_ttf(PAD_X + 1082, ly + 11, "Keluar",  13.5f, COL_LIGHT, 1);
}

static void show_busy_modal(const char *title, const char *subtitle, const char *detail, int pct) {
    sysUtilCheckCallback();
    draw_main_ui();
    gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 175);

    int ow = 760, oh = 280;
    int ox = (SCREEN_W - ow) / 2;
    int oy = (SCREEN_H - oh) / 2;
    gfx_rounded_rect(ox, oy, ow, oh, 22, 0xFF0E0E12, COL_WHITE, 2);
    gfx_text_center(ox + ow / 2, oy + 52, title, 28.0f, COL_WHITE, 1);
    gfx_text_center(ox + ow / 2, oy + 88, subtitle, 17.0f, COL_SILVER, 1);

    char fn[64]; snprintf(fn, sizeof(fn), "%.52s", detail ? detail : "");
    gfx_text_center(ox + ow / 2, oy + 126, fn, 18.5f, COL_WHITE, 1);

    if (pct >= 0) {
        gfx_progress_bar(ox + 56, oy + 152, ow - 112, 24, pct, COL_GREEN);
        char ptxt[16];
        snprintf(ptxt, sizeof(ptxt), "%d%%", pct > 100 ? 100 : pct);
        gfx_text_center(ox + ow / 2, oy + 202, ptxt, 18.0f, COL_GREEN, 1);
    } else {
        gfx_progress_bar(ox + 56, oy + 156, ow - 112, 18, 100, COL_DARK_GRAY);
    }
    gfx_text_center(ox + ow / 2, oy + 244, "Mohon tunggu sampai selesai, jangan cabut hardisk atau matikan PS3...", 14.5f, COL_SILVER, 0);
    gfx_flip();
}

static uint64_t g_last_del_ui_ms = 0;

static void on_delete_progress(int cur_idx, int total_items, const char *name, void *userdata) {
    (void)userdata;
    int is_edge = (cur_idx <= 1 || (total_items > 0 && cur_idx >= total_items));
    if (!is_edge && (cur_idx & 31) != 0) return;
    uint64_t tnow = now_ms();
    if (!is_edge && (tnow - g_last_del_ui_ms) < 350ULL) {
        return;
    }
    g_last_del_ui_ms = tnow;

    char sub[80], det[80];
    int eff_tot = (total_items > 0) ? total_items : cur_idx;
    if (cur_idx > eff_tot) eff_tot = cur_idx;
    int pct = (eff_tot > 0) ? (int)(((uint64_t)cur_idx * 100ULL) / (uint64_t)eff_tot) : 0;
    if (pct >= 100 && cur_idx < eff_tot) pct = 99;
    if (pct > 100) pct = 100;

    snprintf(sub, sizeof(sub), "Menghapus file %d / %d  (%d%%)", cur_idx, eff_tot, pct);
    snprintf(det, sizeof(det), "File: %.48s", name ? name : "");
    show_busy_modal("Deleting...", sub, det, pct);
}

static int g_copy_bg_drawn = 0;

static void render_copy_modal(const CopyProgress *prog, void *userdata) {
    g_last_prog = *prog;
    g_last_prog_ud = userdata;
    CopyDisplayCtx *dctx = (CopyDisplayCtx *)userdata;
    sysUtilCheckCallback();
    if (!g_copy_bg_drawn) {
        draw_main_ui();
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 170);
        g_copy_bg_drawn = 1;
    }

    int ox = 240, oy = 142, ow = 800, oh = 436;
    gfx_rounded_rect(ox, oy, ow, oh, 22, 0xFF0E0E12, COL_WHITE, 2);

    const char *hdr_txt = g_copy_paused ? "PAUSED" : (g_clip_is_cut ? "Moving" : "Copying");
    gfx_text_center(ox + ow / 2, oy + 50, hdr_txt, 32.0f, COL_WHITE, 1);

    const char *disp_name = prog->current_name;
    char step_txt[64];
    snprintf(step_txt, sizeof(step_txt), "%d of %d", prog->current_index, prog->total_files);

    if (dctx && dctx->active && dctx->count > 0) {
        for (int g = 0; g < dctx->count; g++) {
            GameGroup *gr = &dctx->groups[g];
            if (prog->current_index >= gr->start_task && prog->current_index <= gr->end_task) {
                uint64_t tnow = now_ms();
                if (!gr->started) {
                    /* Tutup catatan game sebelumnya jika berpindah game */
                    if (dctx->cur_group >= 0 && dctx->cur_group < dctx->count && dctx->cur_group != g) {
                        GameGroup *prev = &dctx->groups[dctx->cur_group];
                        if (prog->total_copied >= prev->start_bytes)
                            prev->actual_bytes = prog->total_copied - prev->start_bytes;
                        if (tnow >= prev->start_ms)
                            prev->actual_sec = (uint32_t)((tnow - prev->start_ms) / 1000ULL);
                    }
                    gr->started     = 1;
                    gr->start_bytes = prog->total_copied;
                    gr->start_ms    = tnow;
                    dctx->cur_group = g;
                }
                if (prog->total_copied >= gr->start_bytes)
                    gr->actual_bytes = prog->total_copied - gr->start_bytes;
                if (tnow >= gr->start_ms)
                    gr->actual_sec = (uint32_t)((tnow - gr->start_ms) / 1000ULL);
                disp_name = gr->label;
                int f_in_game = prog->current_index - gr->start_task + 1;
                snprintf(step_txt, sizeof(step_txt), "Game %d of %d  (File %d / %d)",
                         g + 1, dctx->count, f_in_game, gr->file_count);

                break;
            }
        }
    }

    gfx_text_center(ox + ow / 2, oy + 78, step_txt, 16.0f, COL_SILVER, 1);

    char fn[64]; snprintf(fn, sizeof(fn), "%.54s", disp_name);
    gfx_text_center(ox + ow / 2, oy + 108, fn, 20.0f, COL_WHITE, 1);

    /* --- BAR ATAS (Ringkas): Progress PER FILE yang sedang disalin --- */
    int cur_file_pct = calc_percent_u64(prog->current_file_copied, prog->current_file_size);
    char s_fc[24], s_ft[24], cur_f[128];
    format_bytes_str(prog->current_file_copied, s_fc, sizeof(s_fc));
    format_bytes_str(prog->current_file_size, s_ft, sizeof(s_ft));
    if (prog->current_file_size > 0) {
        snprintf(cur_f, sizeof(cur_f), "File: %.40s  (%s / %s  -  %d%%)", prog->current_name, s_fc, s_ft, cur_file_pct);
    } else {
        snprintf(cur_f, sizeof(cur_f), "File: %.48s  (%s)", prog->current_name, s_fc);
    }
    gfx_text_center(ox + ow / 2, oy + 136, cur_f, 14.5f, COL_SILVER, 0);
    gfx_progress_bar(ox + 110, oy + 148, ow - 220, 12, cur_file_pct, COL_SILVER);

    /* --- BAR BAWAH (UTAMA & BESAR): Progress TOTAL KESELURUHAN + Estimasi Waktu Sisa --- */
    int bytes_exceeded = (prog->total_bytes > 0 && prog->total_copied > prog->total_bytes && prog->current_index < prog->total_files);
    int tot_pct;
    if (prog->total_bytes > 0 && !bytes_exceeded) {
        tot_pct = calc_percent_u64(prog->total_copied, prog->total_bytes);
    } else {
        tot_pct = calc_percent_u64((uint64_t)prog->current_index, (uint64_t)(prog->total_files > 0 ? prog->total_files : 1));
    }
    if (tot_pct >= 100 && prog->current_index < prog->total_files) tot_pct = 99;

    gfx_text_center(ox + ow / 2, oy + 190, "Total Progress Keseluruhan", 16.0f, COL_LIGHT, 1);
    gfx_progress_bar(ox + 56, oy + 202, ow - 112, 26, tot_pct, COL_WHITE);

    char pct_big[16]; snprintf(pct_big, sizeof(pct_big), "%d%%", tot_pct);
    gfx_text_center(ox + ow / 2, oy + 270, pct_big, 38.0f, COL_WHITE, 1);

    char s_tc[32], s_tt[32], eta[32], tot_stats[160];
    format_bytes_str(prog->total_copied, s_tc, sizeof(s_tc));
    uint32_t disp_eta = prog->eta_seconds;
    if (disp_eta == 0 && prog->current_index > 1 && prog->current_index < prog->total_files && g_copy_batch_start_ms > 0) {
        uint64_t tnow = now_ms();
        if (tnow > g_copy_batch_start_ms + 1000ULL) {
            double el = (double)(tnow - g_copy_batch_start_ms) / 1000.0;
            disp_eta = (uint32_t)((el / (double)prog->current_index) * (double)(prog->total_files - prog->current_index));
        }
    }
    format_eta_str(disp_eta, eta, sizeof(eta));
    if (prog->total_bytes > 0 && !bytes_exceeded) {
        format_bytes_str(prog->total_bytes, s_tt, sizeof(s_tt));
        snprintf(tot_stats, sizeof(tot_stats), "%s / %s  |  %.1f MB/s  |  %s", s_tc, s_tt, prog->speed_mbps, eta);
    } else {
        snprintf(tot_stats, sizeof(tot_stats), "Disalin: %s (File %d/%d)  |  %.1f MB/s  |  %s",
                 s_tc, prog->current_index, prog->total_files, prog->speed_mbps, eta);
    }
    gfx_text_center(ox + ow / 2, oy + 304, tot_stats, 17.5f, COL_SILVER, 1);

    uint64_t tnow_el = now_ms();
    uint32_t el_copy_sec = (g_copy_batch_start_ms > 0 && tnow_el >= g_copy_batch_start_ms)
                           ? (uint32_t)((tnow_el - g_copy_batch_start_ms) / 1000ULL) : 0U;
    char el_copy_str[32], el_copy_line[64];
    format_duration_str(el_copy_sec, el_copy_str, sizeof(el_copy_str));
    snprintf(el_copy_line, sizeof(el_copy_line), "Waktu berjalan: %s", el_copy_str);
    gfx_text_center(ox + ow / 2, oy + 334, el_copy_line, 15.5f, 0xFF7DD3FC, 1);

    /* Tombol (X) Pause / Lanjut  dan  (O) Cancel */
    gfx_ps_btn(ox + ow / 2 - 140, oy + 378, 13, PS_BTN_CROSS, COL_WHITE, COL_BLACK);
    gfx_text_ttf(ox + ow / 2 - 118, oy + 385, g_copy_paused ? "Lanjut" : "Pause", 19.0f, COL_WHITE, 1);

    gfx_ps_btn(ox + ow / 2 + 44, oy + 378, 13, PS_BTN_CIRCLE, COL_DARK_GRAY, COL_WHITE);
    gfx_text_ttf(ox + ow / 2 + 66, oy + 385, "Cancel", 19.0f, COL_WHITE, 1);

    gfx_flip();
}

static int check_pad_cancel(void *userdata) {
    padInfo pi; padData pd;
    memset(&pi, 0, sizeof(pi));
    memset(&pd, 0, sizeof(pd));
    ioPadGetInfo(&pi);
    if (pi.status[0]) {
        ioPadGetData(0, &pd);
        if (pd.len > 0 && pd.BTN_CIRCLE) return 1;
        if (pd.len > 0 && pd.BTN_CROSS) {
            /* Masuk mode PAUSE: tahan proses copy dengan aman sampai user tekan X lagi (Lanjut) atau O (Cancel) */
            uint64_t pause_t0 = now_ms();
            g_copy_paused = 1;
            render_copy_modal(&g_last_prog, g_last_prog_ud);
            /* Tunggu tombol X dilepas dulu */
            int prev_x = 1;
            while (g_running && g_copy_paused) {
                sysUtilCheckCallback();
                memset(&pi, 0, sizeof(pi));
                memset(&pd, 0, sizeof(pd));
                ioPadGetInfo(&pi);
                if (!g_xmb_open && pi.status[0]) {
                    ioPadGetData(0, &pd);
                    if (pd.len > 0) {
                        if (pd.BTN_CIRCLE) { g_copy_paused = 0; return 1; }
                        if (pd.BTN_CROSS && !prev_x) { g_copy_paused = 0; break; }
                        prev_x = pd.BTN_CROSS ? 1 : 0;
                    }
                }
                gfx_flip_idle();
            }
            uint64_t pause_t1 = now_ms();
            if (pause_t1 > pause_t0) {
                uint64_t pdur = pause_t1 - pause_t0;
                if (g_copy_batch_start_ms > 0) g_copy_batch_start_ms += pdur;
                CopyDisplayCtx *dctx_p = (CopyDisplayCtx *)userdata;
                if (dctx_p && dctx_p->cur_group >= 0 && dctx_p->cur_group < dctx_p->count) {
                    if (dctx_p->groups[dctx_p->cur_group].started)
                        dctx_p->groups[dctx_p->cur_group].start_ms += pdur;
                }
            }
            g_copy_paused = 0;
            render_copy_modal(&g_last_prog, g_last_prog_ud);
        }
    }
    return !g_running;
}

static void do_refresh_devices(void) {
    gfx_clear_cover_cache();
    show_busy_modal("Scanning Devices...", "Mendeteksi HDD USB, NTFS & exFAT/GPT...", "Mohon tunggu 1-2 detik...", -1);
    /* Bersihkan sisa onxmb.bat & micro_*.pkg dari sesi sebelumnya agar tidak menumpuk/loop */
    if (fs_path_exists("/dev_hdd0/onxmb.bat")) fs_delete_recursive("/dev_hdd0/onxmb.bat");
    if (fs_path_exists("/dev_hdd0/tmp/nasiva_micro")) fs_delete_recursive("/dev_hdd0/tmp/nasiva_micro");

    rebuild_devices(1);
    refresh_usb_header_status();
    int tot_ntfs = fs_get_ntfs_count() + ntfsro_get_count();
    if (tot_ntfs == 0 && fs_get_exfat_count() == 0) {
        char diag[96];
        fs_get_usb_diag(diag, sizeof(diag));
        snprintf(g_toast, sizeof(g_toast), "NTFS: 0, exFAT: 0 | %s", diag);
    } else if (ntfsro_get_count() > 0) {
        snprintf(g_toast, sizeof(g_toast), "Devices diperbarui! NTFS: %d (RO), exFAT: %d.",
                 tot_ntfs, fs_get_exfat_count());
    } else {
        snprintf(g_toast, sizeof(g_toast), "Devices diperbarui! NTFS: %d, exFAT: %d.",
                 tot_ntfs, fs_get_exfat_count());
    }
    if (!fs_path_exists(g_cur_path) && g_dev_count > 0) {
        strncpy(g_cur_path, g_devices[0].path, sizeof(g_cur_path) - 1);
    }
    reload_files();
}

static void sanitize_folder_name(const char *src, char *dst, size_t dst_len) {
    if (!dst || dst_len == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 32 || c > 126) continue;
        if (c == ':' || c == '/' || c == '\\' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            if (j > 0 && dst[j - 1] != ' ') dst[j++] = ' ';
            continue;
        }
        if (c == ' ' && (j == 0 || dst[j - 1] == ' ')) continue;
        dst[j++] = (char)c;
    }
    while (j > 0 && (dst[j - 1] == ' ' || dst[j - 1] == '.')) j--;
    dst[j] = '\0';
}

static void queue_clipboard(int is_cut) {
    g_clip_count = 0;
    g_clip_is_cut = is_cut;
    int any = (count_selected_entries() > 0);

    if (g_games_mode) {
        int games_q = 0, gd_q = 0;
        for (int i = 0; i < g_game_count && g_clip_count < MAX_CLIPBOARD; i++) {
            if (!(any ? g_entries[i].selected : (i == g_entry_cur))) continue;
            const InstalledGame *g = &g_games[i];

            /* Bentuk nama folder induk: "<Nama Game> [<REGION>]" aman untuk FAT32/NTFS */
            char clean_title[104];
            sanitize_folder_name(g->title, clean_title, sizeof(clean_title));
            if (clean_title[0] == '\0') {
                snprintf(clean_title, sizeof(clean_title), "%s", g->title_id[0] ? g->title_id : "PS3_Game");
            }
            char wrapper[140];
            if (g->title_id[0] && strstr(clean_title, g->title_id) == NULL) {
                snprintf(wrapper, sizeof(wrapper), "%s [%s]", clean_title, g->title_id);
            } else {
                snprintf(wrapper, sizeof(wrapper), "%s", clean_title);
            }

            /* Ambil folder utama game + semua folder gamedata terkait (lewati cache wmtmp) */
            char rel[MAX_RELATED_PATHS][MAX_PATH_LEN];
            int rc = fs_find_related_game_paths("/dev_hdd0", g, rel, MAX_RELATED_PATHS);
            int added_this = 0;
            for (int r = 0; r < rc && g_clip_count < MAX_CLIPBOARD; r++) {
                if (strstr(rel[r], "/tmp/wmtmp") != NULL) continue;
                int dup = 0;
                for (int k = 0; k < g_clip_count; k++) {
                    if (strcmp(g_clip_paths[k], rel[r]) == 0) { dup = 1; break; }
                }
                if (dup) continue;
                const char *sl = strrchr(rel[r], '/');
                const char *base = (sl && sl[1]) ? (sl + 1) : rel[r];
                snprintf(g_clip_paths[g_clip_count],  MAX_PATH_LEN, "%s", rel[r]);
                snprintf(g_clip_names[g_clip_count],  256, "%s/%s", wrapper, base);
                snprintf(g_clip_labels[g_clip_count], 256, "%s", wrapper);
                g_clip_count++;
                added_this++;
                if (strcmp(rel[r], g->main_path) != 0) gd_q++;
            }
            if (added_this > 0) games_q++;
            g_entries[i].selected = 0;
        }
        if (games_q > 0) {
            if (gd_q > 0) {
                snprintf(g_toast, sizeof(g_toast), "%d game (+%d gamedata) siap di-%s. Buka folder USB lalu Paste here.",
                         games_q, gd_q, is_cut ? "pindah" : "salin");
            } else {
                snprintf(g_toast, sizeof(g_toast), "%d game siap di-%s. Buka folder tujuan di USB lalu Paste here.",
                         games_q, is_cut ? "pindah" : "salin");
            }
        } else {
            snprintf(g_toast, sizeof(g_toast), "Tidak ada folder game yang bisa disalin.");
        }
        return;
    }

    for (int i = 0; i < g_entry_count && g_clip_count < MAX_CLIPBOARD; i++) {
        if (any ? g_entries[i].selected : (i == g_entry_cur)) {
            size_t pl = strlen(g_cur_path);
            snprintf(g_clip_paths[g_clip_count], MAX_PATH_LEN,
                     (pl > 0 && g_cur_path[pl - 1] == '/') ? "%s%s" : "%s/%s",
                     g_cur_path, g_entries[i].name);
            snprintf(g_clip_names[g_clip_count], 256, "%s", g_entries[i].name);
            snprintf(g_clip_labels[g_clip_count], 256, "%s", (!g_games_mode && !g_saves_mode && g_entry_titles[i][0]) ? g_entry_titles[i] : g_entries[i].name);
            g_entries[i].selected = 0;
            g_clip_count++;
        }
    }
    snprintf(g_toast, sizeof(g_toast), "%d item siap di-%s. Pindah ke folder tujuan lalu Paste here.",
             g_clip_count, is_cut ? "pindah" : "salin");
}

static void execute_copy_to_dir(const char *target_dir) {
    if (g_clip_count == 0) return;
    fs_mkdir_p(target_dir);

    int alloc_max = MAX_TASKS;
    CopyTask *tasks = (CopyTask *)calloc((size_t)alloc_max, sizeof(CopyTask));
    if (!tasks) { alloc_max = 32768; tasks = (CopyTask *)calloc((size_t)alloc_max, sizeof(CopyTask)); }
    if (!tasks) { alloc_max = 16384; tasks = (CopyTask *)calloc((size_t)alloc_max, sizeof(CopyTask)); }
    if (!tasks) return;

    show_busy_modal("Preparing Copy...", "Menghitung total ukuran file antrean", target_dir, -1);

    int task_count = 0;
    uint64_t total_bytes = 0;
    size_t dl = strlen(target_dir);

    /* Catat rentang task per nama folder game agar progress & laporan Copy Selesai tampil nama game */
    CopyDisplayCtx *dctx = (CopyDisplayCtx *)calloc(1, sizeof(CopyDisplayCtx));
    if (dctx) dctx->cur_group = -1;
    int has_multi_file_folder = 0;

    for (int i = 0; i < g_clip_count; i++) {
        if (g_clip_count > 1) {
            char psub[64];
            snprintf(psub, sizeof(psub), "Memindai antrean %d dari %d...", i + 1, g_clip_count);
            const char *plbl = g_clip_labels[i][0] ? g_clip_labels[i] : g_clip_names[i];
            show_busy_modal("Preparing Copy...", psub, plbl, ((i + 1) * 100) / g_clip_count);
        }
        /* Hindari duplikasi jika user menandai .iso.0 sekaligus .iso.1 */
        if (is_split_iso_cont(g_clip_paths[i])) {
            int skip = 0;
            for (int k = 0; k < g_clip_count; k++) {
                char b0[MAX_PATH_LEN];
                if (is_split_iso_first(g_clip_paths[k], b0, sizeof(b0)) &&
                    strncasecmp(g_clip_paths[i], b0, strlen(b0)) == 0) {
                    skip = 1; break;
                }
            }
            if (skip) continue;
        }
        int prev_tasks = task_count;
        uint64_t prev_bytes = total_bytes;
        char dst[MAX_PATH_LEN];
        snprintf(dst, sizeof(dst), (dl > 0 && target_dir[dl - 1] == '/') ? "%s%s" : "%s/%s",
                 target_dir, g_clip_names[i]);
        fs_collect_copy_tasks(g_clip_paths[i], dst, tasks, &task_count, alloc_max, &total_bytes);

        int added = task_count - prev_tasks;
        uint64_t added_bytes = total_bytes - prev_bytes;
        if (added > 1 || strcmp(g_clip_labels[i], g_clip_names[i]) != 0) has_multi_file_folder = 1;

        if (added > 0 && dctx) {
            const char *lbl = g_clip_labels[i][0] ? g_clip_labels[i] : g_clip_names[i];
            if (dctx->count > 0 && strcmp(dctx->groups[dctx->count - 1].label, lbl) == 0) {
                /* Gabungkan beberapa folder region dari 1 folder game yang sama ke 1 baris laporan */
                GameGroup *gr = &dctx->groups[dctx->count - 1];
                gr->end_task    = task_count;
                gr->total_bytes += added_bytes;
                gr->file_count  += added;
            } else if (dctx->count < MAX_COPY_SUMMARY) {
                GameGroup *gr = &dctx->groups[dctx->count++];
                snprintf(gr->label, sizeof(gr->label), "%s", lbl);
                gr->start_task   = prev_tasks + 1;
                gr->end_task     = task_count;
                gr->bytes_before = prev_bytes;
                gr->total_bytes  = added_bytes;
                gr->file_count   = added;
            }
        }
    }

    if (dctx) {
        dctx->active = has_multi_file_folder;
        /* Periksa PER GAME: di mode FAT32 fast-scan, file non-split bernilai 0 sementara file split (.66600)
         * tetap dihitung sehingga total_bytes tidak 0 tapi jauh lebih kecil dari total asli semua game.
         * Gunakan tag ukuran di nama folder [6,04 GB] jika lebih besar dari angka scan parsial, lalu jumlahkan SEMUA game! */
        uint64_t running_est = 0;
        int adjusted = 0;
        for (int g = 0; g < dctx->count; g++) {
            uint64_t cur_sz = dctx->groups[g].total_bytes;
            uint64_t tag_sz = parse_size_from_name(dctx->groups[g].label);
            if (tag_sz > cur_sz) {
                cur_sz = tag_sz;
                adjusted = 1;
            }
            dctx->groups[g].bytes_before = running_est;
            dctx->groups[g].total_bytes  = cur_sz;
            running_est += cur_sz;
        }
        if (adjusted && running_est > total_bytes) {
            total_bytes = running_est;
        }
    }

    if (task_count >= alloc_max) {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                 "Antrean mencapai batas %d file. Bagi copy jadi 2 tahap agar tidak ada file terlewat.", alloc_max);
        g_focus = 5;
        free(dctx);
        free(tasks);
        reload_files();
        return;
    }

    if (task_count > 0) {
        char space_root[64] = "";
        const char *drv_lbl = "Drive tujuan";
        if (strncmp(target_dir, "/dev_hdd0", 9) == 0) {
            snprintf(space_root, sizeof(space_root), "/dev_hdd0/");
            drv_lbl = "HDD0";
        } else if (strncmp(target_dir, "/dev_usb", 8) == 0 && strlen(target_dir) >= 11) {
            snprintf(space_root, sizeof(space_root), "%.11s/", target_dir);
            drv_lbl = "USB";
        } else if (strchr(target_dir, ':') != NULL) {
            snprintf(space_root, sizeof(space_root), "%.60s", target_dir);
            drv_lbl = "USB NTFS";
        }
        uint64_t hfree = 0;
        if (space_root[0] && fs_get_disk_space(space_root, NULL, &hfree) == 0 && hfree > 0) {
            uint64_t margin = 100ULL * 1024ULL * 1024ULL; /* sisakan 100 MB aman */
            if (total_bytes + margin > hfree) {
                char s_need[24], s_free[24];
                format_bytes_str(total_bytes, s_need, sizeof(s_need));
                format_bytes_str(hfree, s_free, sizeof(s_free));
                snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                         "%s tidak cukup! Butuh %s, sisa hanya %s.", drv_lbl, s_need, s_free);
                g_focus = 5;
                free(dctx);
                free(tasks);
                reload_files();
                return;
            }
        }
    }

    if (task_count > 0) {
        char err[256] = "";
        g_copy_batch_start_ms = now_ms();
        g_copy_bg_drawn = 0;
        int rc = fs_execute_copy_queue(tasks, task_count, total_bytes, render_copy_modal, check_pad_cancel, dctx, &g_copy_summary, err, sizeof(err));
        if (rc == 0) {
            if (g_clip_is_cut) {
                show_busy_modal("Deleting...", "Menghitung total file sumber yang akan dihapus...", "", -1);
                int total_del_files = 0;
                for (int i = 0; i < g_clip_count; i++) total_del_files += fs_count_tree_items(g_clip_paths[i]);
                if (total_del_files < 1) total_del_files = g_clip_count;
                int done = 0;
                g_last_del_ui_ms = 0;
                for (int i = 0; i < g_clip_count; i++) {
                    fs_delete_recursive_cb(g_clip_paths[i], &done, total_del_files, on_delete_progress, NULL);
                }
            }
            if (has_multi_file_folder && dctx && dctx->count > 0) {
                /* Finalisasi grup terakhir menggunakan total_bytes & total_sec aktual */
                if (dctx->cur_group >= 0 && dctx->cur_group < dctx->count) {
                    GameGroup *last = &dctx->groups[dctx->cur_group];
                    if (g_copy_summary.total_bytes >= last->start_bytes)
                        last->actual_bytes = g_copy_summary.total_bytes - last->start_bytes;
                    uint64_t tnow = now_ms();
                    if (last->started && tnow >= last->start_ms)
                        last->actual_sec = (uint32_t)((tnow - last->start_ms) / 1000ULL);
                }
                g_copy_summary.count = dctx->count;
                uint64_t grand_bytes = g_copy_summary.total_bytes > 0 ? g_copy_summary.total_bytes : total_bytes;
                for (int g = 0; g < dctx->count; g++) {
                    const GameGroup *gr = &dctx->groups[g];
                    uint64_t sz = (gr->actual_bytes > 0) ? gr->actual_bytes : gr->total_bytes;
                    if (sz == 0 && dctx->count == 1) sz = grand_bytes;
                    snprintf(g_copy_summary.items[g].name, 256, "%s", gr->label);
                    g_copy_summary.items[g].size_bytes   = sz;
                    g_copy_summary.items[g].merged_parts = 0;
                    if (dctx->count == 1) {
                        g_copy_summary.items[g].elapsed_sec = g_copy_summary.total_sec;
                    } else if (gr->actual_sec > 0) {
                        g_copy_summary.items[g].elapsed_sec = gr->actual_sec;
                    } else if (grand_bytes > 0 && sz > 0) {
                        g_copy_summary.items[g].elapsed_sec =
                            (uint32_t)(((double)sz / (double)grand_bytes) * (double)g_copy_summary.total_sec);
                    } else {
                        g_copy_summary.items[g].elapsed_sec = 0;
                    }
                }
            }
            char sz[32]; format_bytes_str(g_copy_summary.total_bytes > 0 ? g_copy_summary.total_bytes : total_bytes, sz, sizeof(sz));
            snprintf(g_toast, sizeof(g_toast), "Selesai! %d game (%s) disalin ke %s",
                     (has_multi_file_folder && dctx && dctx->count > 0) ? dctx->count : task_count, sz, target_dir);
            g_clip_count = 0;
            g_last_copy_to_game = (strcmp(target_dir, "/dev_hdd0/game") == 0) ? 1 : 0;
            g_modal_btn = 0;
            g_focus = 6; /* Tampilkan modal ringkasan hasil copy (nama, ukuran, waktu per game!) */
        } else if (rc == 1) {
            snprintf(g_toast, sizeof(g_toast), "Proses dibatalkan oleh pengguna.");
        } else {
            snprintf(g_err_modal_msg, sizeof(g_err_modal_msg), "Kode %d: %s", rc, err[0] ? err : "I/O Error");
            g_focus = 5;
        }
    } else {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg), "File sumber tidak terbaca. Tekan SELECT untuk refresh USB.");
        g_focus = 5;
    }
    free(dctx);
    free(tasks);
    reload_files();
}

static int is_ps3_game_data_dir(const char *dir_path) {
    char p[MAX_PATH_LEN];
    size_t pl = strlen(dir_path);
    const char *sep = (pl > 0 && dir_path[pl - 1] == '/') ? "" : "/";
    snprintf(p, sizeof(p), "%s%sPARAM.SFO", dir_path, sep);
    if (fs_path_exists(p)) return 1;
    snprintf(p, sizeof(p), "%s%sUSRDIR", dir_path, sep);
    if (fs_path_exists(p)) return 1;
    snprintf(p, sizeof(p), "%s%sLICDIR", dir_path, sep);
    if (fs_path_exists(p)) return 1;
    snprintf(p, sizeof(p), "%s%sTROPDIR", dir_path, sep);
    if (fs_path_exists(p)) return 1;
    return 0;
}

static void execute_copy_to_game(void) {
    queue_clipboard(0);
    if (g_clip_count == 0) return;

    /* Jika user menandai folder pembungkus (misal "WipEout HD [NPEA00057]..."),
     * otomatis ambil folder Title ID di dalamnya (misal "NPEA00057") agar langsung
     * masuk ke /dev_hdd0/game/NPEA00057. Jika sudah memilih NPEA00057 langsung,
     * langsung disalin apa adanya. */
    char (*new_paths)[MAX_PATH_LEN]  = calloc(MAX_CLIPBOARD, sizeof(*new_paths));
    char (*new_names)[256]           = calloc(MAX_CLIPBOARD, sizeof(*new_names));
    char (*new_labels)[256]          = calloc(MAX_CLIPBOARD, sizeof(*new_labels));
    FileEntry *subs                  = calloc(64, sizeof(FileEntry));
    if (new_paths && new_names && new_labels && subs) {
        int new_cnt = 0;
        for (int i = 0; i < g_clip_count && new_cnt < MAX_CLIPBOARD; i++) {
            int unwrapped = 0;
            if (!is_ps3_game_data_dir(g_clip_paths[i])) {
                int sc = fs_list_dir(g_clip_paths[i], subs, 64);
                size_t pl = strlen(g_clip_paths[i]);
                const char *sep = (pl > 0 && g_clip_paths[i][pl - 1] == '/') ? "" : "/";
                int has_game_sub = 0;
                for (int s = 0; s < sc; s++) {
                    if (!subs[s].is_dir) continue;
                    char sub_path[MAX_PATH_LEN];
                    snprintf(sub_path, sizeof(sub_path), "%s%s%s", g_clip_paths[i], sep, subs[s].name);
                    if (is_ps3_game_data_dir(sub_path)) { has_game_sub = 1; break; }
                }
                if (has_game_sub) {
                    /* Ambil SEMUA folder isi di dalam folder game (misal NPEA00057 / BLESxxxx + folder DATA-nya)
                     * untuk masuk ke /dev_hdd0/game/, sambil tetap menampilkan nama folder gamenya di progress & laporan */
                    for (int s = 0; s < sc && new_cnt < MAX_CLIPBOARD; s++) {
                        if (!subs[s].is_dir) continue;
                        if (subs[s].name[0] == '.') continue;
                        snprintf(new_paths[new_cnt],  MAX_PATH_LEN, "%s%s%s", g_clip_paths[i], sep, subs[s].name);
                        snprintf(new_names[new_cnt],  256, "%s", subs[s].name);
                        snprintf(new_labels[new_cnt], 256, "%s", g_clip_names[i]);
                        new_cnt++;
                        unwrapped = 1;
                    }
                }
            }
            if (!unwrapped && new_cnt < MAX_CLIPBOARD) {
                snprintf(new_paths[new_cnt],  MAX_PATH_LEN, "%s", g_clip_paths[i]);
                snprintf(new_names[new_cnt],  256, "%s", g_clip_names[i]);
                snprintf(new_labels[new_cnt], 256, "%s", g_clip_names[i]);
                new_cnt++;
            }
        }
        if (new_cnt > 0) {
            memcpy(g_clip_paths,  new_paths,  (size_t)new_cnt * sizeof(*new_paths));
            memcpy(g_clip_names,  new_names,  (size_t)new_cnt * sizeof(*new_names));
            memcpy(g_clip_labels, new_labels, (size_t)new_cnt * sizeof(*new_labels));
            g_clip_count = new_cnt;
        }
    }
    free(new_paths);
    free(new_names);
    free(new_labels);
    free(subs);

    execute_copy_to_dir("/dev_hdd0/game");
}

static int is_ps3_savedata_dir(const char *dir_path) {
    char p[MAX_PATH_LEN];
    size_t pl = strlen(dir_path);
    const char *sep = (pl > 0 && dir_path[pl - 1] == '/') ? "" : "/";
    snprintf(p, sizeof(p), "%s%sPARAM.SFO", dir_path, sep);
    if (!fs_path_exists(p)) return 0;
    snprintf(p, sizeof(p), "%s%sPARAM.PFD", dir_path, sep);
    return fs_path_exists(p);
}

static void execute_copy_and_resign_savedata(void) {
    queue_clipboard(0);
    if (g_clip_count == 0) return;

    const char *dst_root = save_resign_get_user_dir();
    fs_mkdir_p(dst_root);

    /* Jika user menandai folder pembungkus (misal PS3/SAVEDATA atau folder nama game),
     * otomatis ambil folder savedata di dalamnya (yang berisi PARAM.SFO + PARAM.PFD). */
    char (*new_paths)[MAX_PATH_LEN]  = calloc(MAX_CLIPBOARD, sizeof(*new_paths));
    char (*new_names)[256]           = calloc(MAX_CLIPBOARD, sizeof(*new_names));
    char (*new_labels)[256]          = calloc(MAX_CLIPBOARD, sizeof(*new_labels));
    FileEntry *subs                  = calloc(64, sizeof(FileEntry));
    if (new_paths && new_names && new_labels && subs) {
        int new_cnt = 0;
        for (int i = 0; i < g_clip_count && new_cnt < MAX_CLIPBOARD; i++) {
            int unwrapped = 0;
            if (!is_ps3_savedata_dir(g_clip_paths[i])) {
                int sc = fs_list_dir(g_clip_paths[i], subs, 64);
                size_t pl = strlen(g_clip_paths[i]);
                const char *sep = (pl > 0 && g_clip_paths[i][pl - 1] == '/') ? "" : "/";
                for (int s = 0; s < sc && new_cnt < MAX_CLIPBOARD; s++) {
                    if (!subs[s].is_dir || subs[s].name[0] == '.') continue;
                    char sub_path[MAX_PATH_LEN];
                    snprintf(sub_path, sizeof(sub_path), "%s%s%s", g_clip_paths[i], sep, subs[s].name);
                    if (is_ps3_savedata_dir(sub_path)) {
                        snprintf(new_paths[new_cnt],  MAX_PATH_LEN, "%s", sub_path);
                        snprintf(new_names[new_cnt],  256, "%s", subs[s].name);
                        snprintf(new_labels[new_cnt], 256, "%s", g_clip_names[i]);
                        new_cnt++;
                        unwrapped = 1;
                    }
                }
            }
            if (!unwrapped && new_cnt < MAX_CLIPBOARD) {
                snprintf(new_paths[new_cnt],  MAX_PATH_LEN, "%s", g_clip_paths[i]);
                snprintf(new_names[new_cnt],  256, "%s", g_clip_names[i]);
                snprintf(new_labels[new_cnt], 256, "%s", g_clip_names[i]);
                new_cnt++;
            }
        }
        if (new_cnt > 0) {
            memcpy(g_clip_paths,  new_paths,  (size_t)new_cnt * sizeof(*new_paths));
            memcpy(g_clip_names,  new_names,  (size_t)new_cnt * sizeof(*new_names));
            memcpy(g_clip_labels, new_labels, (size_t)new_cnt * sizeof(*new_labels));
            g_clip_count = new_cnt;
        }
    }
    free(new_paths);
    free(new_names);
    free(new_labels);
    free(subs);

    /* Simpan daftar nama folder tujuan sebelum execute_copy_to_dir mengosongkan g_clip_count */
    char (*resign_dirs)[MAX_PATH_LEN] = calloc((size_t)g_clip_count, sizeof(*resign_dirs));
    int resign_cnt = 0;
    if (resign_dirs) {
        for (int i = 0; i < g_clip_count; i++) {
            snprintf(resign_dirs[resign_cnt++], MAX_PATH_LEN, "%s/%s", dst_root, g_clip_names[i]);
        }
    }

    execute_copy_to_dir(dst_root);

    /* Jika copy berhasil (g_focus == 6), langsung Auto-Resign semua savedata ke PS3 ini! */
    if (g_focus == 6 && resign_dirs && resign_cnt > 0) {
        int ok = 0, fail = 0;
        char last_err[128] = "";
        for (int i = 0; i < resign_cnt; i++) {
            char sub[64];
            snprintf(sub, sizeof(sub), "Resign Savedata %d dari %d ke IDPS/Akun PS3 ini...", i + 1, resign_cnt);
            const char *sl = strrchr(resign_dirs[i], '/');
            show_busy_modal("Resigning Savedata...", sub, sl ? sl + 1 : resign_dirs[i], ((i + 1) * 100) / resign_cnt);
            char err[128] = "";
            if (save_resign_folder(resign_dirs[i], err, sizeof(err)) == 0) ok++;
            else { fail++; if (err[0]) snprintf(last_err, sizeof(last_err), "%s", err); }
        }
        g_last_copy_to_game = 1; /* Tampilkan tombol Rebuild Database di layar Copy Selesai! */
        if (fail == 0) {
            snprintf(g_toast, sizeof(g_toast), "Selesai! %d savedata disalin & di-resign! Jalankan Rebuild Database agar muncul di XMB.", ok);
        } else {
            snprintf(g_toast, sizeof(g_toast), "Resign: %d sukses, %d gagal (%s).", ok, fail, last_err);
        }
    }
    free(resign_dirs);
}

static void resign_selected_hdd_saves(void) {
    if (!g_saves_mode || g_save_count == 0) return;
    int any = (count_selected_entries() > 0);
    int total = any ? count_selected_entries() : 1;
    int cur = 0, ok = 0, fail = 0;
    char last_err[128] = "";
    for (int i = 0; i < g_save_count; i++) {
        if (any ? g_entries[i].selected : (i == g_entry_cur)) {
            cur++;
            char sub[64];
            snprintf(sub, sizeof(sub), "Resign Savedata %d dari %d ke PS3 ini...", cur, total);
            show_busy_modal("Resigning Savedata...", sub, g_saves[i].title, (cur * 100) / total);
            char err[128] = "";
            if (save_resign_folder(g_saves[i].full_path, err, sizeof(err)) == 0) ok++;
            else { fail++; if (err[0]) snprintf(last_err, sizeof(last_err), "%s", err); }
            g_entries[i].selected = 0;
        }
    }
    if (fail == 0) {
        snprintf(g_info_modal_title, sizeof(g_info_modal_title), "Resign Savedata Berhasil!");
        snprintf(g_info_modal_msg, sizeof(g_info_modal_msg), "%d savedata berhasil di-resign ke IDPS & Akun PS3 ini.", ok);
        g_focus = 7;
    } else {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg), "Resign: %d sukses, %d gagal (%s)", ok, fail, last_err);
        g_focus = 5;
    }
}

static void prepare_pkg_install_dialog(int multi_mode) {
    g_pkg_count = 0;
    g_pkg_total_sz = 0;
    size_t pl = strlen(g_cur_path);
    const char *sep = (pl > 0 && g_cur_path[pl - 1] == '/') ? "" : "/";

    if (!multi_mode) {
        /* Mode SATUAN: hanya 1 file .PKG yang sedang disorot */
        if (g_entry_count > 0 && !g_entries[g_entry_cur].is_dir && has_ext(g_entries[g_entry_cur].name, ".pkg")) {
            snprintf(g_pkg_paths[0], MAX_PATH_LEN, "%s%s%s", g_cur_path, sep, g_entries[g_entry_cur].name);
            snprintf(g_pkg_names[0], 256, "%s", g_entries[g_entry_cur].name);
            g_pkg_total_sz = g_entries[g_entry_cur].size;
            g_pkg_count = 1;
        }
    } else {
        /* Mode MULTI / AUTO-PARTS: semua .PKG yang ditandai Kotak, atau otomatis semua PART serangkaian */
        int any = (count_selected_entries() > 0);
        if (any) {
            for (int i = 0; i < g_entry_count && g_pkg_count < 64; i++) {
                if (g_entries[i].selected && !g_entries[i].is_dir && has_ext(g_entries[i].name, ".pkg")) {
                    snprintf(g_pkg_paths[g_pkg_count], MAX_PATH_LEN, "%s%s%s", g_cur_path, sep, g_entries[i].name);
                    snprintf(g_pkg_names[g_pkg_count], 256, "%s", g_entries[i].name);
                    g_pkg_total_sz += g_entries[i].size;
                    g_pkg_count++;
                }
            }
        } else if (g_entry_count > 0 && !g_entries[g_entry_cur].is_dir && has_ext(g_entries[g_entry_cur].name, ".pkg")) {
            const char *cur_name = g_entries[g_entry_cur].name;
            for (int i = 0; i < g_entry_count && g_pkg_count < 64; i++) {
                if (!g_entries[i].is_dir && has_ext(g_entries[i].name, ".pkg")) {
                    if (i == g_entry_cur || pkg_is_same_series(cur_name, g_entries[i].name)) {
                        snprintf(g_pkg_paths[g_pkg_count], MAX_PATH_LEN, "%s%s%s", g_cur_path, sep, g_entries[i].name);
                        snprintf(g_pkg_names[g_pkg_count], 256, "%s", g_entries[i].name);
                        g_pkg_total_sz += g_entries[i].size;
                        g_pkg_count++;
                    }
                }
            }
        }
    }

    if (g_pkg_count > 0) {
        g_modal_btn = 0;
        g_focus = 3;
    } else {
        snprintf(g_toast, sizeof(g_toast), "Sorot atau tandai file .PKG terlebih dahulu.");
    }
}

static void render_pkg_install_modal(const PkgInstallProgress *prog, void *userdata) {
    (void)userdata;
    if (prog) g_last_pkg_prog = *prog;
    if (!g_copy_bg_drawn) {
        draw_main_ui();
        gfx_blend_rect(0, 0, SCREEN_W, SCREEN_H, COL_BLACK, 175);
        g_copy_bg_drawn = 1;
    }

    int ox = 160, oy = 118, ow = 960, oh = 484;
    gfx_rounded_rect(ox, oy, ow, oh, 22, 0xFF101828, COL_WHITE, 2);

    /* Header: Memasang PKG... (kiri) | PKG X dari Y (kanan) */
    gfx_text_ttf(ox + 36, oy + 52, g_copy_paused ? "PAUSED (Memasang PKG)" : "Memasang PKG...", 28.0f,
                 g_copy_paused ? 0xFFFACC15 : COL_WHITE, 1);
    char badge[48];
    snprintf(badge, sizeof(badge), "PKG %d dari %d", prog->pkg_index, prog->pkg_total);
    gfx_rounded_rect(ox + ow - 200, oy + 24, 166, 36, 12, 0xFF1D3557, 0xFF60A5FA, 1);
    gfx_text_center(ox + ow - 117, oy + 48, badge, 16.5f, COL_WHITE, 1);

    /* Nama PKG saat ini + path file internal yang sedang diekstrak */
    char pnm[84], ent[96];
    snprintf(pnm, sizeof(pnm), "%.76s", prog->pkg_name);
    snprintf(ent, sizeof(ent), "%.88s", prog->cur_entry);
    gfx_text_ttf(ox + 36, oy + 98, pnm, 20.0f, COL_WHITE, 1);
    gfx_text_ttf(ox + 36, oy + 126, ent, 15.0f, COL_SILVER, 0);

    /* Progress Bar 1: PKG saat ini */
    int bx = ox + 36, bw = ow - 72;
    int pct1 = calc_percent_u64(prog->pkg_copied, prog->pkg_size);
    gfx_rounded_rect(bx, oy + 148, bw, 22, 11, 0xFF1E293B, 0xFF475569, 1);
    int fw1 = (bw * pct1) / 100;
    if (fw1 > 10) gfx_rounded_rect(bx, oy + 148, fw1, 22, 11, 0xFF38BDF8, 0, 0);

    char pc1[24], pt1[24], l1[96];
    format_bytes_str(prog->pkg_copied, pc1, sizeof(pc1));
    format_bytes_str(prog->pkg_size, pt1, sizeof(pt1));
    snprintf(l1, sizeof(l1), "%d%%   %s / %s", pct1, pc1, pt1);
    gfx_text_ttf(bx, oy + 196, l1, 18.0f, COL_WHITE, 1);

    /* Progress Bar 2: Total Antrian */
    int pct2 = calc_percent_u64(prog->queue_copied, prog->queue_total);
    char qc[24], qt[24], l2[112];
    format_bytes_str(prog->queue_copied, qc, sizeof(qc));
    format_bytes_str(prog->queue_total, qt, sizeof(qt));
    snprintf(l2, sizeof(l2), "Total antrian (%d%%): %s / %s", pct2, qc, qt);
    gfx_text_ttf(bx, oy + 232, l2, 16.0f, 0xFFCBD5E1, 1);
    gfx_rounded_rect(bx, oy + 244, bw, 18, 9, 0xFF1E293B, 0xFF475569, 1);
    int fw2 = (bw * pct2) / 100;
    if (fw2 > 10) gfx_rounded_rect(bx, oy + 244, fw2, 18, 9, 0xFF4ADE80, 0, 0);

    /* Kotak Kecepatan, Estimasi Sisa Waktu, & Antrian Berikutnya */
    gfx_rounded_rect(bx, oy + 282, bw, 116, 14, 0xFF162036, 0xFF334155, 1);
    uint32_t eta = prog->eta_seconds;
    uint32_t eh = eta / 3600U, em = (eta % 3600U) / 60U, es = eta % 60U;
    char el_str[32], eta_str[48], spd_line[160];
    format_duration_str(prog->elapsed_seconds, el_str, sizeof(el_str));
    if (eta > 0 && eta < 86400U * 7U) {
        if (eh > 0) snprintf(eta_str, sizeof(eta_str), "Sisa %u jam %u mnt %u dtk", eh, em, es);
        else        snprintf(eta_str, sizeof(eta_str), "Sisa %u mnt %u dtk", em, es);
        snprintf(spd_line, sizeof(spd_line), "%.1f MB/dtk  |  Berjalan: %s  |  %s",
                 prog->speed_mbps, el_str, eta_str);
    } else {
        snprintf(spd_line, sizeof(spd_line), "%.1f MB/dtk  |  Berjalan: %s  |  Menghitung sisa waktu...",
                 prog->speed_mbps, el_str);
    }
    gfx_text_ttf(bx + 20, oy + 314, spd_line, 17.0f, 0xFF7DD3FC, 1);

    if (prog->next_pkg_name[0]) {
        char nxt[112];
        snprintf(nxt, sizeof(nxt), "Berikutnya: %.82s", prog->next_pkg_name);
        gfx_text_ttf(bx + 20, oy + 346, nxt, 15.0f, COL_SILVER, 0);
    } else {
        gfx_text_ttf(bx + 20, oy + 346, "Berikutnya: - (PKG terakhir dalam antrian)", 15.0f, COL_SILVER, 0);
    }
    gfx_text_ttf(bx + 20, oy + 378, "Jangan matikan PS3 atau cabut USB selama proses pemasangan.", 14.5f, 0xFFFCA5A5, 0);

    /* Tombol Pause (X) & Batalkan (O) */
    gfx_ps_btn(ox + ow / 2 - 150, oy + 438, 13, PS_BTN_CROSS, COL_DARK_GRAY, COL_WHITE);
    gfx_text_ttf(ox + ow / 2 - 128, oy + 445, g_copy_paused ? "Lanjut" : "Pause", 19.0f, COL_WHITE, 1);

    gfx_ps_btn(ox + ow / 2 + 40, oy + 438, 13, PS_BTN_CIRCLE, COL_DARK_GRAY, COL_WHITE);
    gfx_text_ttf(ox + ow / 2 + 62, oy + 445, "Batalkan", 19.0f, COL_WHITE, 1);

    gfx_flip();
}

static int check_pkg_pad_cancel(void *userdata) {
    (void)userdata;
    padInfo pi; padData pd;
    memset(&pi, 0, sizeof(pi));
    memset(&pd, 0, sizeof(pd));
    ioPadGetInfo(&pi);
    if (pi.status[0]) {
        ioPadGetData(0, &pd);
        if (pd.len > 0 && pd.BTN_CIRCLE) return 1;
        if (pd.len > 0 && pd.BTN_CROSS) {
            g_copy_paused = 1;
            render_pkg_install_modal(&g_last_pkg_prog, NULL);
            int prev_x = 1;
            while (g_running && g_copy_paused) {
                sysUtilCheckCallback();
                memset(&pi, 0, sizeof(pi));
                memset(&pd, 0, sizeof(pd));
                ioPadGetInfo(&pi);
                if (!g_xmb_open && pi.status[0]) {
                    ioPadGetData(0, &pd);
                    if (pd.len > 0) {
                        if (pd.BTN_CIRCLE) { g_copy_paused = 0; return 1; }
                        if (pd.BTN_CROSS && !prev_x) { g_copy_paused = 0; break; }
                        prev_x = pd.BTN_CROSS ? 1 : 0;
                    }
                }
                gfx_flip_idle();
            }
            g_copy_paused = 0;
            render_pkg_install_modal(&g_last_pkg_prog, NULL);
        }
    }
    return !g_running;
}

static void execute_pkg_queue(void) {
    if (g_pkg_count <= 0) return;

    /* Cek kecukupan sisa ruang HDD0 sebelum ekstraksi */
    uint64_t hfree = 0;
    if (fs_get_disk_space("/dev_hdd0/", NULL, &hfree) == 0 && hfree > 0) {
        uint64_t margin = 100ULL * 1024ULL * 1024ULL;
        if (g_pkg_total_sz + margin > hfree) {
            char sn[24], sf[24];
            format_bytes_str(g_pkg_total_sz, sn, sizeof(sn));
            format_bytes_str(hfree, sf, sizeof(sf));
            snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                     "HDD0 tidak cukup! Butuh %s, sisa HDD0 hanya %s.", sn, sf);
            g_focus = 5;
            return;
        }
    }

    g_copy_bg_drawn = 0;
    g_copy_paused   = 0;
    memset(&g_pkg_summary, 0, sizeof(g_pkg_summary));
    int rc = pkg_install_queue_direct(g_pkg_paths, g_pkg_names, g_pkg_count, "/dev_hdd0",
                                      render_pkg_install_modal, check_pkg_pad_cancel, NULL, &g_pkg_summary);

    for (int i = 0; i < g_entry_count; i++) g_entries[i].selected = 0;

    if (rc == 1) {
        snprintf(g_toast, sizeof(g_toast), "Instalasi PKG dibatalkan oleh pengguna.");
        g_focus = 0;
    } else if (rc == 0) {
        g_pkg_res_scroll = 0;
        g_modal_btn = (g_pkg_summary.micro_queued > 0) ? 1 : 0;
        g_focus = 14;
    } else {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg), "Gagal memulai instalasi PKG (kode %d).", rc);
        g_focus = 5;
    }
    reload_files();
}

static void prepare_delete_installed_games(void) {
    if (!g_games_mode || g_game_count == 0) return;
    g_del_path_count  = 0;
    g_del_game_count  = 0;
    g_del_cache_count = 0;
    g_del_total_bytes = 0;
    g_del_est_items   = 0;
    g_del_first_title[0] = '\0';

    int any = (count_selected_entries() > 0);
    for (int i = 0; i < g_game_count; i++) {
        if (any ? g_entries[i].selected : (i == g_entry_cur)) {
            ensure_game_size_computed(i);
            g_del_total_bytes += g_games[i].size;
            g_del_est_items   += g_games[i].item_count;
            if (g_del_game_count == 0) snprintf(g_del_first_title, sizeof(g_del_first_title), "%s", g_games[i].title);
            g_del_game_count++;
            char rel[MAX_RELATED_PATHS][MAX_PATH_LEN];
            int rc = fs_find_related_game_paths("/dev_hdd0", &g_games[i], rel, MAX_RELATED_PATHS);
            for (int r = 0; r < rc && g_del_path_count < 256; r++) {
                int dup = 0;
                for (int k = 0; k < g_del_path_count; k++) {
                    if (strcmp(g_del_paths[k], rel[r]) == 0) { dup = 1; break; }
                }
                if (!dup) {
                    snprintf(g_del_paths[g_del_path_count++], MAX_PATH_LEN, "%s", rel[r]);
                    if (strcmp(rel[r], g_games[i].main_path) != 0) g_del_cache_count++;
                }
            }
        }
    }

    if (g_del_path_count > 0) {
        g_modal_btn = 1; /* Default di Batal agar aman tidak salah pencet */
        g_focus = 9;
    }
}

static int is_xmb_game_dir(const char *path) {
    if (!path) return 0;
    const char *pfx = "/dev_hdd0/game/";
    size_t pl = strlen(pfx);
    if (strncmp(path, pfx, pl) != 0) return 0;
    const char *tid = path + pl;
    if (!tid[0] || strchr(tid, '/') != NULL) return 0;
    char sfo[MAX_PATH_LEN];
    snprintf(sfo, sizeof(sfo), "%s/PARAM.SFO", path);
    return fs_path_exists(sfo) ? 1 : 0;
}

/* Mode Hapus Cepat Game XMB:
 * Menghapus semua file berat (USRDIR, TROPDIR, dll -> kapasitas langsung lega)
 * tetapi menyisakan PARAM.SFO & ICON0.PNG (~20 KB) agar ikon XMB tidak rusak/abu-abu
 * dan bisa langsung dihapus 1 detik lewat XMB (Segitiga -> Delete) tanpa Rebuild Database.
 * Jika folder sudah kosong (hanya tersisa PARAM.SFO/ICON0.PNG), hapus total foldernya. */
static int smart_delete_xmb_game_dir(const char *dir_path, int *done, int total_del_files) {
    FileEntry *ents = (FileEntry *)calloc(256, sizeof(FileEntry));
    if (!ents) {
        fs_delete_recursive_cb(dir_path, done, total_del_files, on_delete_progress, NULL);
        return 0;
    }
    int cnt = fs_list_dir(dir_path, ents, 256);
    int deleted_heavy = 0;
    for (int i = 0; i < cnt; i++) {
        if (strcasecmp(ents[i].name, "PARAM.SFO") == 0 ||
            strcasecmp(ents[i].name, "ICON0.PNG") == 0) {
            continue;
        }
        char sub[MAX_PATH_LEN];
        snprintf(sub, sizeof(sub), "%s/%s", dir_path, ents[i].name);
        fs_delete_recursive_cb(sub, done, total_del_files, on_delete_progress, NULL);
        deleted_heavy++;
    }
    free(ents);
    if (deleted_heavy == 0) {
        /* Sudah berupa stub ~20 KB (dihapus kedua kalinya) -> hapus total */
        fs_delete_recursive_cb(dir_path, done, total_del_files, on_delete_progress, NULL);
        return 0;
    }
    /* Ganti ICON0.PNG dengan ikon MERAH "SUDAH DIHAPUS" agar langsung mencolok di XMB */
    size_t dlen = 0;
    unsigned char *dbuf = fs_read_small_file("/dev_hdd0/game/NASIVA001/USRDIR/del_icon.png", 262144, &dlen);
    if (dbuf && dlen > 0) {
        char icon_dst[MAX_PATH_LEN];
        snprintf(icon_dst, sizeof(icon_dst), "%s/ICON0.PNG", dir_path);
        FILE *fp = fopen(icon_dst, "wb");
        if (fp) {
            fwrite(dbuf, 1, dlen, fp);
            fclose(fp);
        }
        free(dbuf);
    }
    return 1;
}

static void execute_delete_installed_games(void) {
    int total_del_files = g_del_est_items;
    if (total_del_files < 1) {
        show_busy_modal("Deleting...", "Menyiapkan penghapusan game & cache...", "", -1);
        for (int i = 0; i < g_del_path_count; i++) {
            total_del_files += fs_count_tree_items(g_del_paths[i]);
        }
    } else {
        show_busy_modal("Deleting...", "Menghapus game & cache (mode cepat)...", g_del_first_title, 1);
    }
    if (total_del_files < 1) total_del_files = g_del_path_count;
    int done = 0;
    g_last_del_ui_ms = 0;
    g_del_done_xmb_count = 0;
    g_del_done_other_count = 0;
    g_del_done_game_count = g_del_game_count;
    g_del_done_bytes = g_del_total_bytes;
    snprintf(g_del_done_first_title, sizeof(g_del_done_first_title), "%s", g_del_first_title);

    for (int i = 0; i < g_del_path_count; i++) {
        if (is_xmb_game_dir(g_del_paths[i])) {
            if (smart_delete_xmb_game_dir(g_del_paths[i], &done, total_del_files))
                g_del_done_xmb_count++;
            else
                g_del_done_other_count++;
        } else {
            fs_delete_recursive_cb(g_del_paths[i], &done, total_del_files, on_delete_progress, NULL);
            g_del_done_other_count++;
        }
    }
    reload_files();
    if (g_del_done_xmb_count > 0) {
        snprintf(g_toast, sizeof(g_toast), "Selesai! Isi %d game XMB dihapus (sisakan PARAM.SFO). Hapus ikon di XMB (~1 dtk).",
                 g_del_done_xmb_count);
    } else {
        snprintf(g_toast, sizeof(g_toast), "Selesai! %d game dihapus permanen.", g_del_game_count);
    }
    g_modal_btn = (g_del_done_xmb_count > 0) ? 1 : 0;
    g_focus = 15;
}

static void trigger_rebuild_database(void) {
    show_busy_modal("Rebuild Database...", "Melepas USB aman & menyiapkan Rebuild Database", "PS3 akan restart otomatis...", 100);
    fs_ntfs_unmount_all();
    fs_exfat_unmount_all();
    ntfsro_unmount_all();
    fs_mkdir_p("/dev_hdd0/mms");
#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen("/dev_hdd0/mms/db.err",
                     SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) == 0) {
        const uint8_t flag[4] = { 0x00, 0x00, 0x03, 0xE9 };
        u64 written = 0;
        sysLv2FsWrite(fd, flag, 4, &written);
        sysLv2FsClose(fd);
    }
    sysLv2FsUnlink("/dev_hdd0/tmp/turnoff");
    usleep(300000);
    lv2syscall3(379, 0x8201, 0, 0);
#endif
    g_running = 0;
}

static void on_bench_step(const char *subtitle, const char *detail, int pct) {
    show_busy_modal("Benchmarking...", subtitle, detail, pct);
}

static void open_hdd_health_modal(void) {
    show_busy_modal("Cek Kesehatan HDD...", "Membaca data SMART Hardisk Internal PS3", "Device: /dev_hdd0 (read-only)", -1);
    double prev_w = g_hdd_health.write_mbps;
    double prev_r = g_hdd_health.read_mbps;
    int    prev_sp = g_hdd_health.has_speed;
    char   prev_v[128];
    snprintf(prev_v, sizeof(prev_v), "%s", g_hdd_health.speed_verdict);

    hdd_health_read(&g_hdd_health);
    if (prev_sp && !g_hdd_health.has_speed) {
        g_hdd_health.has_speed  = 1;
        g_hdd_health.write_mbps = prev_w;
        g_hdd_health.read_mbps  = prev_r;
        snprintf(g_hdd_health.speed_verdict, sizeof(g_hdd_health.speed_verdict), "%s", prev_v);
    }
    g_hdd_health_loaded = 1;
    g_focus = 10;
}

static void run_hdd_speed_bench(void) {
    if (hdd_health_run_speed_test(&g_hdd_health, on_bench_step) != 0) {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg), "Gagal menguji kecepatan HDD internal (/dev_hdd0/tmp).");
        g_focus = 5;
        return;
    }
    g_focus = 10;
}

static void build_usb_pick_list(int mode) {
    g_usb_pick_count = 0;
    g_usb_pick_cur   = 0;
    g_usb_pick_mode  = mode;

    int nc = fs_get_ntfs_count();
    for (int i = 0; i < nc && g_usb_pick_count < MAX_DEVICES; i++) {
        const char *nm = fs_get_ntfs_name(i);
        if (!nm) continue;
        UsbPickItem *it = &g_usb_pick[g_usb_pick_count++];
        memset(it, 0, sizeof(*it));
        const char *tag = (strncasecmp(nm, "ext", 3) == 0) ? "EXT" : "NTFS";
        snprintf(it->label, sizeof(it->label), "USB %s", nm);
        snprintf(it->tag, sizeof(it->tag), "%s", tag);
        snprintf(it->path, sizeof(it->path), "%s:/", nm);
        snprintf(it->mount_name, sizeof(it->mount_name), "%s", nm);
        fs_get_disk_space(it->path, NULL, &it->free_bytes);
    }

    int ec = fs_get_exfat_count();
    for (int i = 0; i < ec && g_usb_pick_count < MAX_DEVICES; i++) {
        const char *nm = fs_get_exfat_name(i);
        if (!nm) continue;
        UsbPickItem *it = &g_usb_pick[g_usb_pick_count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->label, sizeof(it->label), "USB %s", nm);
        snprintf(it->tag, sizeof(it->tag), "exFAT");
        snprintf(it->path, sizeof(it->path), "%s:/", nm);
        snprintf(it->mount_name, sizeof(it->mount_name), "%s", nm);
        fs_get_disk_space(it->path, NULL, &it->free_bytes);
    }

    int rco = ntfsro_get_count();
    for (int i = 0; i < rco && g_usb_pick_count < MAX_DEVICES; i++) {
        const char *nm = ntfsro_get_name(i);
        if (!nm) continue;
        UsbPickItem *it = &g_usb_pick[g_usb_pick_count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->label, sizeof(it->label), "USB NTFS %d", i);
        snprintf(it->tag, sizeof(it->tag), "NTFS RO");
        snprintf(it->path, sizeof(it->path), "%s:/", nm);
        snprintf(it->mount_name, sizeof(it->mount_name), "%s", nm);
        fs_get_disk_space(it->path, NULL, &it->free_bytes);
    }

    uint32_t mask = probe_usb_mask();
    for (int u = 0; u < 8 && g_usb_pick_count < MAX_DEVICES; u++) {
        if ((mask & (1U << u)) && !(g_ejected_fat32_mask & (1U << u))) {
            UsbPickItem *it = &g_usb_pick[g_usb_pick_count++];
            memset(it, 0, sizeof(*it));
            snprintf(it->label, sizeof(it->label), "USB fat%d (/dev_usb00%d)", u, u);
            snprintf(it->tag, sizeof(it->tag), "FAT32");
            snprintf(it->path, sizeof(it->path), "/dev_usb00%d", u);
            fs_get_disk_space(it->path, NULL, &it->free_bytes);
        }
    }

    if (mode == USB_PICK_EJECT && g_usb_pick_count >= 2) {
        UsbPickItem *all = &g_usb_pick[g_usb_pick_count++];
        memset(all, 0, sizeof(*all));
        snprintf(all->label, sizeof(all->label), "Eject Semua USB Terpasang (%d drive)", g_usb_pick_count - 1);
        snprintf(all->tag, sizeof(all->tag), "SEMUA");
        all->is_all = 1;
    }
}

static void execute_usb_speed_item(const UsbPickItem *it) {
    if (!it || it->is_all) return;
    if (usb_speed_test_run(it->label, it->tag, it->path, &g_usb_speed, on_bench_step) != 0) {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                 "Gagal menguji %s. Pastikan USB terpasang benar lalu tekan SELECT.", it->label);
        g_focus = 5;
        return;
    }
    g_usb_hdr_state  = 2;
    g_usb_hdr_mbps   = g_usb_speed.read_mbps;
    g_usb_hdr_rating = g_usb_speed.rating;
    g_focus = 12;
}

static void execute_usb_eject_item(const UsbPickItem *it) {
    if (!it) return;
    gfx_clear_cover_cache();

    if (it->is_all) {
        show_busy_modal("Ejecting USB...", "Melepas semua drive USB (NTFS, EXT, FAT32) dengan aman", "", -1);
        int nc = 0, fc = 0;
        fs_eject_all_usb(&nc, &fc);
        g_ejected_fat32_mask = probe_usb_mask();
        rebuild_devices(0);
        refresh_usb_header_status();
        if (g_cur_path[0] != '@' && strncmp(g_cur_path, "/dev_hdd0", 9) != 0) {
            strcpy(g_cur_path, "/dev_hdd0");
            for (int i = 0; i < g_dev_count; i++) {
                if (strcmp(g_devices[i].path, "/dev_hdd0") == 0) { g_dev_cur = i; break; }
            }
        }
        reload_files();
        snprintf(g_info_modal_title, sizeof(g_info_modal_title), "Semua USB Aman Dicabut!");
        snprintf(g_info_modal_msg, sizeof(g_info_modal_msg),
                 "%d partisi NTFS/EXT & %d drive FAT32 sudah dilepas aman. Silakan cabut kabel USB.", nc, fc);
        g_focus = 7;
        return;
    }

    int is_fat32 = (strcmp(it->tag, "FAT32") == 0);
    char sub[96];
    snprintf(sub, sizeof(sub), "Melepas %s [%s] dengan aman...", it->label, it->tag);
    show_busy_modal("Ejecting USB...", sub, "", -1);

    int ejected_cur = (strncmp(g_cur_path, it->path, strlen(it->path)) == 0);
    if (is_fat32) {
        fs_eject_fat32_usb(it->path);
        int slot = -1;
        if (strlen(it->path) >= 11 && it->path[10] >= '0' && it->path[10] <= '7') {
            slot = it->path[10] - '0';
        }
        if (slot >= 0) g_ejected_fat32_mask |= (1U << slot);
    } else if (strncasecmp(it->mount_name, "exfat", 5) == 0) {
        fs_exfat_unmount_one(it->mount_name);
    } else if (strncasecmp(it->mount_name, "ntfsro", 6) == 0) {
        ntfsro_unmount_one(it->mount_name);
    } else {
        fs_ntfs_unmount_one(it->mount_name);
    }

    rebuild_devices(0);
    refresh_usb_header_status();
    if (ejected_cur) {
        strcpy(g_cur_path, "/dev_hdd0");
        for (int i = 0; i < g_dev_count; i++) {
            if (strcmp(g_devices[i].path, "/dev_hdd0") == 0) { g_dev_cur = i; break; }
        }
    }
    reload_files();

    snprintf(g_info_modal_title, sizeof(g_info_modal_title), "%s Aman Dicabut!", it->label);
    snprintf(g_info_modal_msg, sizeof(g_info_modal_msg),
             "Drive [%s] sudah dilepas aman (USB lain tetap aktif). Silakan cabut kabelnya.", it->tag);
    g_focus = 7;
}

static void open_junk_cleaner_modal(void) {
    show_busy_modal("Scan Sampah HDD0...", "Mencari sisa .PKG, file temp, & gamedata yatim", "/dev_hdd0 (aman, tidak sentuh game)", -1);
    g_junk_count  = fs_scan_junk_items("/dev_hdd0", g_junk_items, MAX_JUNK_ITEMS);
    g_junk_cur    = 0;
    g_junk_scroll = 0;
    if (g_junk_count == 0) {
        snprintf(g_info_modal_title, sizeof(g_info_modal_title), "HDD0 Sudah Bersih!");
        snprintf(g_info_modal_msg, sizeof(g_info_modal_msg),
                 "Tidak ditemukan sisa .PKG, file temp, ataupun gamedata yatim di /dev_hdd0.");
        g_focus = 7;
        return;
    }
    g_focus = 13;
}

static void execute_junk_clean(void) {
    int sel_cnt = 0, total_items = 0;
    uint64_t freed_b = 0;
    for (int i = 0; i < g_junk_count; i++) {
        if (g_junk_items[i].selected) {
            sel_cnt++;
            total_items += g_junk_items[i].item_count;
            freed_b     += g_junk_items[i].size;
        }
    }
    if (sel_cnt == 0) {
        snprintf(g_toast, sizeof(g_toast), "Tandai minimal 1 item sampah dengan tombol Kotak.");
        return;
    }
    if (total_items < 1) total_items = sel_cnt;
    show_busy_modal("Membersihkan Sampah...", "Menghapus file sampah & gamedata yatim...", "", 1);
    int done = 0;
    g_last_del_ui_ms = 0;
    for (int i = 0; i < g_junk_count; i++) {
        if (g_junk_items[i].selected) {
            fs_delete_recursive_cb(g_junk_items[i].path, &done, total_items, on_delete_progress, NULL);
        }
    }
    reload_files();
    char sz_s[32];
    format_bytes_str(freed_b, sz_s, sizeof(sz_s));
    snprintf(g_info_modal_title, sizeof(g_info_modal_title), "Pembersihan Selesai!");
    snprintf(g_info_modal_msg, sizeof(g_info_modal_msg),
             "%d item sampah dihapus. Ruang HDD0 dibebaskan: %s.", sel_cnt, sz_s);
    g_focus = 7;
}

static void execute_backup_savedata_to_usb(void) {
    const char *usb_root = NULL;
    for (int i = 0; i < g_dev_count; i++) {
        if (g_devices[i].icon == ICON_USB) {
            usb_root = g_devices[i].path;
            break;
        }
    }
    if (!usb_root) {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                 "Colokkan USB terlebih dahulu untuk Backup Savedata, lalu tekan SELECT.");
        g_focus = 5;
        return;
    }

    g_clip_count  = 0;
    g_clip_is_cut = 0;

    if (g_saves_mode && g_save_count > 0 && count_selected_entries() > 0) {
        for (int i = 0; i < g_save_count && g_clip_count < MAX_CLIPBOARD; i++) {
            if (g_entries[i].selected) {
                snprintf(g_clip_paths[g_clip_count], MAX_PATH_LEN, "%s", g_saves[i].full_path);
                snprintf(g_clip_names[g_clip_count], 256, "%s", g_saves[i].dir_name);
                snprintf(g_clip_labels[g_clip_count], 256, "%s", g_saves[i].title);
                g_clip_count++;
            }
        }
    } else {
        SavedataEntry *tmp = (SavedataEntry *)calloc(MAX_SAVEDATA_LIST, sizeof(SavedataEntry));
        if (tmp) {
            save_resign_init();
            int sc = fs_scan_savedata(save_resign_get_user_dir(), tmp, MAX_SAVEDATA_LIST);
            for (int i = 0; i < sc && g_clip_count < MAX_CLIPBOARD; i++) {
                snprintf(g_clip_paths[g_clip_count], MAX_PATH_LEN, "%s", tmp[i].full_path);
                snprintf(g_clip_names[g_clip_count], 256, "%s", tmp[i].dir_name);
                snprintf(g_clip_labels[g_clip_count], 256, "%s", tmp[i].title);
                g_clip_count++;
            }
            free(tmp);
        }
    }

    if (g_clip_count == 0) {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                 "Tidak ada savedata internal yang ditemukan di /dev_hdd0.");
        g_focus = 5;
        return;
    }

    char dst_dir[MAX_PATH_LEN];
    size_t ul = strlen(usb_root);
    const char *sep = (ul > 0 && usb_root[ul - 1] == '/') ? "" : "/";
    snprintf(dst_dir, sizeof(dst_dir), "%s%sNASIVA_BACKUP_SAVEDATA", usb_root, sep);
    fs_mkdir_p(dst_dir);
    execute_copy_to_dir(dst_dir);
}

static void open_usb_picker(int mode) {
    build_usb_pick_list(mode);
    if (g_usb_pick_count == 0) {
        snprintf(g_err_modal_msg, sizeof(g_err_modal_msg),
                 "Tidak ada USB/HDD Eksternal terpasang. Colokkan USB lalu tekan SELECT.");
        g_focus = 5;
        return;
    }
    if (mode == USB_PICK_SPEED && g_usb_pick_count == 1) {
        execute_usb_speed_item(&g_usb_pick[0]);
        return;
    }
    g_focus = 11;
}

static void run_menu_action(int idx) {
    g_focus = 0;
    g_toast[0] = '\0';
    if (idx == 0) {
        queue_clipboard(0);
        execute_copy_to_dir("/dev_hdd0/PS3ISO");
    } else if (idx == 1) {
        execute_copy_to_game();
    } else if (idx == 2) {
        if (g_saves_mode) resign_selected_hdd_saves();
        else              execute_copy_and_resign_savedata();
    } else if (idx == 3) {
        execute_backup_savedata_to_usb();
    } else if (idx == 4) {
        prepare_pkg_install_dialog(0); /* Satuan */
    } else if (idx == 5) {
        prepare_pkg_install_dialog(1); /* Multi / Auto-Parts */
    } else if (idx == 6) {
        queue_clipboard(0);
    } else if (idx == 7) {
        queue_clipboard(1);
    } else if (idx == 8) {
        if (g_games_mode || g_saves_mode) {
            snprintf(g_toast, sizeof(g_toast), "Buka dulu folder tujuan di USB / HDD Eksternal lalu tekan Paste here.");
            return;
        }
        execute_copy_to_dir(g_cur_path);
    } else if (idx == 9) {
        char nf[MAX_PATH_LEN];
        for (int n = 1; n < 100; n++) {
            size_t pl = strlen(g_cur_path);
            snprintf(nf, sizeof(nf), (pl > 0 && g_cur_path[pl - 1] == '/') ? "%sNewFolder_%d" : "%s/NewFolder_%d", g_cur_path, n);
            if (!fs_path_exists(nf)) { fs_mkdir_p(nf); break; }
        }
        reload_files();
        snprintf(g_toast, sizeof(g_toast), "Folder baru berhasil dibuat.");
    } else if (idx == 10) {
        if (g_games_mode) { prepare_delete_installed_games(); return; }
        int any = (count_selected_entries() > 0);
        show_busy_modal("Deleting...", "Menghitung total file yang akan dihapus...", "", -1);
        int total_del_files = 0;
        for (int i = 0; i < g_entry_count; i++) {
            if (any ? g_entries[i].selected : (i == g_entry_cur)) {
                char p[MAX_PATH_LEN];
                if (g_saves_mode && i < g_save_count) {
                    snprintf(p, sizeof(p), "%s", g_saves[i].full_path);
                } else {
                    size_t pl = strlen(g_cur_path);
                    snprintf(p, sizeof(p), (pl > 0 && g_cur_path[pl - 1] == '/') ? "%s%s" : "%s/%s", g_cur_path, g_entries[i].name);
                }
                total_del_files += fs_count_tree_items(p);
            }
        }
        int done = 0;
        int xmb_smart_cnt = 0;
        int other_del_cnt = 0;
        uint64_t freed_bytes = 0;
        char first_nm[128] = "";
        g_last_del_ui_ms = 0;
        for (int i = 0; i < g_entry_count; i++) {
            if (any ? g_entries[i].selected : (i == g_entry_cur)) {
                char p[MAX_PATH_LEN];
                if (g_saves_mode && i < g_save_count) {
                    snprintf(p, sizeof(p), "%s", g_saves[i].full_path);
                } else {
                    size_t pl = strlen(g_cur_path);
                    snprintf(p, sizeof(p), (pl > 0 && g_cur_path[pl - 1] == '/') ? "%s%s" : "%s/%s", g_cur_path, g_entries[i].name);
                }
                if (is_xmb_game_dir(p)) {
                    if (!first_nm[0]) snprintf(first_nm, sizeof(first_nm), "%s", g_entries[i].name);
                    if (g_entries[i].size > 0) freed_bytes += g_entries[i].size;
                    if (smart_delete_xmb_game_dir(p, &done, total_del_files))
                        xmb_smart_cnt++;
                    else
                        other_del_cnt++;
                } else {
                    if (g_entries[i].size > 0) freed_bytes += g_entries[i].size;
                    fs_delete_recursive_cb(p, &done, total_del_files, on_delete_progress, NULL);
                    other_del_cnt++;
                }
            }
        }
        reload_files();
        if (xmb_smart_cnt > 0) {
            g_del_done_xmb_count = xmb_smart_cnt;
            g_del_done_other_count = other_del_cnt;
            g_del_done_game_count = xmb_smart_cnt + other_del_cnt;
            g_del_done_bytes = freed_bytes;
            snprintf(g_del_done_first_title, sizeof(g_del_done_first_title), "%s", first_nm);
            snprintf(g_toast, sizeof(g_toast), "Selesai! Isi %d game XMB dihapus. Hapus ikon di XMB (~1 dtk).", xmb_smart_cnt);
            g_modal_btn = 1;
            g_focus = 15;
        } else {
            snprintf(g_toast, sizeof(g_toast), "Selesai! %d file/folder telah dihapus permanen.", done);
        }
    } else if (idx == 11) {
        for (int i = 0; i < g_entry_count; i++) {
            g_entries[i].selected = 1;
            if (g_games_mode && !g_games[i].size_known) ensure_game_size_computed(i);
        }
    } else if (idx == 12) {
        cycle_sort_mode();
    } else if (idx == 13) {
        do_refresh_devices();
    } else if (idx == 14) {
        open_hdd_health_modal();
    } else if (idx == 15) {
        open_usb_picker(USB_PICK_SPEED);
    } else if (idx == 16) {
        open_junk_cleaner_modal();
    } else if (idx == 17) {
        open_usb_picker(USB_PICK_EJECT);
    } else if (idx == 18) {
        g_modal_btn = 0;
        g_focus = 8;
    }
}

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;
    sysUtilRegisterCallback(0, sysutil_cb, NULL);
    ioPadInit(7);
    if (gfx_init() != 0) return 1;

    gfx_load_fonts("/dev_hdd0/game/NASIVA001/USRDIR/fonts/DejaVuSans.ttf",
                   "/dev_hdd0/game/NASIVA001/USRDIR/fonts/DejaVuSans-Bold.ttf");
    gfx_load_branding("/dev_hdd0/game/NASIVA001/USRDIR/bg.png",
                      "/dev_hdd0/game/NASIVA001/USRDIR/logo.png");

    /* Tampilkan splash screen langsung < 0.2 detik agar tidak layar hitam lama saat startup */
    gfx_draw_bg();
    gfx_text_center(SCREEN_W / 2, SCREEN_H / 2 - 20, "NASIVA STORAGE", 42.0f, COL_WHITE, 1);
    gfx_text_center(SCREEN_W / 2, SCREEN_H / 2 + 24, "nasivabekasi.com  |  Memuat perangkat...", 18.0f, COL_SILVER, 0);
    gfx_flip();

    rebuild_devices(1);
    /* Buka /dev_hdd0 lebih dulu (instan!) sementara USB NTFS sudah siap di sidebar kiri */
    strcpy(g_cur_path, "/dev_hdd0");
    for (int i = 0; i < g_dev_count; i++) {
        if (strcmp(g_devices[i].path, "/dev_hdd0") == 0) { g_dev_cur = i; break; }
    }
    reload_files();

    padInfo pi; padData pd;
    uint32_t prev = 0;
    g_start_ms = now_ms();
    fs_get_ps3_sysinfo(&g_sysinfo);
    hdd_health_read(&g_hdd_health);
    g_hdd_health_loaded = 1;
    refresh_usb_header_status();
    uint64_t hold_start = 0, last_rep = 0, last_input_ms = now_ms(), last_usb_check = now_ms(), last_sys_check = now_ms(), last_hdd_check = now_ms();
    int dirty = 1;
    int last_min = -1;

    while (g_running) {
        sysUtilCheckCallback();
        if (g_need_redraw) { dirty = 1; g_need_redraw = 0; }
        ioPadGetInfo(&pi);
        uint32_t btn = 0;
        if (!g_xmb_open && pi.status[0]) {
            ioPadGetData(0, &pd);
            if (pd.BTN_UP)       btn |= (1 << 0);
            if (pd.BTN_DOWN)     btn |= (1 << 1);
            if (pd.BTN_CROSS)    btn |= (1 << 2);
            if (pd.BTN_CIRCLE)   btn |= (1 << 3);
            if (pd.BTN_SQUARE)   btn |= (1 << 4);
            if (pd.BTN_TRIANGLE) btn |= (1 << 5);
            if (pd.BTN_L1)       btn |= (1 << 6);
            if (pd.BTN_R1)       btn |= (1 << 7);
            if (pd.BTN_START)    btn |= (1 << 8);
            if (pd.BTN_SELECT)   btn |= (1 << 9);
            if (pd.BTN_LEFT)     btn |= (1 << 10);
            if (pd.BTN_RIGHT)    btn |= (1 << 11);
            if (pd.BTN_R2)       btn |= (1 << 12);
            if (pd.BTN_L2)       btn |= (1 << 13);
        }

        uint32_t fresh_p = btn & ~prev;
        uint32_t p = fresh_p;
        uint64_t t = now_ms();
        int fast_scroll = (btn & (1 << 13)) ? 1 : 0;

        if (btn & ((1 << 0) | (1 << 1))) {
            uint64_t init_delay = fast_scroll ? 150ULL : 240ULL;
            uint64_t rep_delay  = fast_scroll ? 50ULL  : 60ULL;
            if (!(prev & ((1 << 0) | (1 << 1)))) { hold_start = t; last_rep = t; }
            else if ((t - hold_start) > init_delay && (t - last_rep) > rep_delay) {
                p |= (btn & ((1 << 0) | (1 << 1)));
                last_rep = t;
            }
        }
        if (btn) last_input_ms = t;
        prev = btn;

        if ((t - last_sys_check) >= 1000 && !g_xmb_open) {
            last_sys_check = t;
            fs_get_ps3_sysinfo(&g_sysinfo);
            dirty = 1;
        }
        if ((t - last_hdd_check) >= 30000 && !g_xmb_open && g_hdd_health.smart_ok && g_focus < 3) {
            last_hdd_check = t;
            double pw = g_hdd_health.write_mbps, pr = g_hdd_health.read_mbps;
            int psp = g_hdd_health.has_speed;
            char pv[128]; snprintf(pv, sizeof(pv), "%s", g_hdd_health.speed_verdict);
            hdd_health_read(&g_hdd_health);
            if (psp && !g_hdd_health.has_speed) {
                g_hdd_health.has_speed = 1; g_hdd_health.write_mbps = pw; g_hdd_health.read_mbps = pr;
                snprintf(g_hdd_health.speed_verdict, sizeof(g_hdd_health.speed_verdict), "%s", pv);
            }
            dirty = 1;
        }
        if ((t - last_usb_check) > 2000 && g_focus < 3) {
            last_usb_check = t;
            uint32_t cur_mask = probe_usb_mask();
            if (cur_mask != g_usb_mask) {
                rebuild_devices(0);
                refresh_usb_header_status();
                snprintf(g_toast, sizeof(g_toast), "Perubahan USB terdeteksi! Tekan SELECT jika HDD NTFS/exFAT.");
                dirty = 1;
            }
        }

        if (p) {
            dirty = 1;
            if (p & (1 << 8)) { g_running = 0; break; }

            if (g_focus == 15) {
                if ((p & (1 << 10)) || (p & (1 << 11))) g_modal_btn ^= 1;
                if (p & (1 << 2)) {
                    if (g_modal_btn == 0) g_focus = 0;
                    else { g_running = 0; break; }
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 14) {
                if ((p & (1 << 0)) && g_pkg_res_scroll > 0) g_pkg_res_scroll--;
                if ((p & (1 << 1)) && g_pkg_res_scroll + 6 < g_pkg_summary.count) g_pkg_res_scroll++;
                if (p & (1 << 10)) g_modal_btn = (g_modal_btn + 2) % 3;
                if (p & (1 << 11)) g_modal_btn = (g_modal_btn + 1) % 3;
                if (p & (1 << 2)) {
                    if (g_modal_btn == 0) g_focus = 0;
                    else if (g_modal_btn == 1) { g_running = 0; break; }
                    else { g_modal_btn = 0; g_focus = 8; } /* Rebuild Database */
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 13) {
                int jstep = fast_scroll ? 7 : 1;
                if ((p & (1 << 0)) && g_junk_count > 0) {
                    if (g_junk_cur == 0 && (fresh_p & (1 << 0))) {
                        g_junk_cur = g_junk_count - 1;
                        g_junk_scroll = (g_junk_count > 7) ? (g_junk_count - 7) : 0;
                    } else if (g_junk_cur > 0) {
                        g_junk_cur -= jstep;
                        if (g_junk_cur < 0) g_junk_cur = 0;
                        if (g_junk_cur < g_junk_scroll) g_junk_scroll = g_junk_cur;
                    }
                }
                if ((p & (1 << 1)) && g_junk_count > 0) {
                    if (g_junk_cur == g_junk_count - 1 && (fresh_p & (1 << 1))) {
                        g_junk_cur = 0;
                        g_junk_scroll = 0;
                    } else if (g_junk_cur + 1 < g_junk_count) {
                        g_junk_cur += jstep;
                        if (g_junk_cur >= g_junk_count) g_junk_cur = g_junk_count - 1;
                        if (g_junk_cur >= g_junk_scroll + 7) g_junk_scroll = g_junk_cur - 6;
                    }
                }
                if (p & (1 << 4)) {
                    if (g_junk_count > 0) g_junk_items[g_junk_cur].selected ^= 1;
                }
                if (p & (1 << 2)) execute_junk_clean();
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 12) {
                if (p & (1 << 2)) {
                    UsbPickItem cur_it;
                    memset(&cur_it, 0, sizeof(cur_it));
                    snprintf(cur_it.label, sizeof(cur_it.label), "%s", g_usb_speed.device_label);
                    snprintf(cur_it.tag,   sizeof(cur_it.tag),   "%s", g_usb_speed.device_tag);
                    snprintf(cur_it.path,  sizeof(cur_it.path),  "%s", g_usb_speed.device_path);
                    execute_usb_speed_item(&cur_it);
                }
                if (p & (1 << 5)) {
                    build_usb_pick_list(USB_PICK_SPEED);
                    if (g_usb_pick_count > 0) g_focus = 11;
                    else g_focus = 0;
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 11) {
                if (p & (1 << 0)) g_usb_pick_cur = (g_usb_pick_cur + g_usb_pick_count - 1) % g_usb_pick_count;
                if (p & (1 << 1)) g_usb_pick_cur = (g_usb_pick_cur + 1) % g_usb_pick_count;
                if (p & (1 << 2)) {
                    UsbPickItem chosen = g_usb_pick[g_usb_pick_cur];
                    if (g_usb_pick_mode == USB_PICK_EJECT) execute_usb_eject_item(&chosen);
                    else                                   execute_usb_speed_item(&chosen);
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 10) {
                if (p & (1 << 2)) open_hdd_health_modal();
                if (p & (1 << 4)) run_hdd_speed_bench();
                if ((p & (1 << 5)) && g_hdd_health.frozen_skipped) {
                    hdd_health_clear_journal();
                    open_hdd_health_modal();
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 9) {
                if (p & ((1 << 10) | (1 << 11))) g_modal_btn ^= 1;
                if (p & (1 << 2)) {
                    if (g_modal_btn == 0) execute_delete_installed_games();
                    else g_focus = 0;
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 8) {
                if (p & ((1 << 10) | (1 << 11))) g_modal_btn ^= 1;
                if (p & (1 << 2)) {
                    if (g_modal_btn == 0) { trigger_rebuild_database(); break; }
                    else g_focus = 0;
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 6) {
                if (g_last_copy_to_game && (p & ((1 << 10) | (1 << 11)))) g_modal_btn ^= 1;
                if (p & (1 << 2)) {
                    if (g_last_copy_to_game && g_modal_btn == 1) { g_modal_btn = 0; g_focus = 8; }
                    else g_focus = 0;
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 5 || g_focus == 7) {
                if (p & ((1 << 2) | (1 << 3))) g_focus = 0;
            } else if (g_focus == 4) {
                if (p & ((1 << 10) | (1 << 11))) g_modal_btn ^= 1;
                if (p & (1 << 2)) {
                    if (g_modal_btn == 0) { g_running = 0; break; } /* Exit to XMB */
                    else g_focus = 0;
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (g_focus == 3) {
                if (p & ((1 << 10) | (1 << 11))) g_modal_btn ^= 1;
                if (p & (1 << 2)) {
                    if (g_modal_btn == 0) execute_pkg_queue();
                    else g_focus = 0;
                }
                if (p & (1 << 3)) g_focus = 0;
            } else if (p & (1 << 9)) {
                do_refresh_devices();
            } else if (g_focus == 2) {
                if (p & (1 << 0)) g_menu_cur = (g_menu_cur + MENU_COUNT - 1) % MENU_COUNT;
                if (p & (1 << 1)) g_menu_cur = (g_menu_cur + 1) % MENU_COUNT;
                if (p & (1 << 2)) run_menu_action(g_menu_cur);
                if (p & ((1 << 3) | (1 << 5))) g_focus = 0;
            } else if (g_focus == 1) {
                if ((p & (1 << 0)) && g_dev_count > 0) {
                    if (g_dev_cur > 0) g_dev_cur--;
                    else if (fresh_p & (1 << 0)) g_dev_cur = g_dev_count - 1;
                }
                if ((p & (1 << 1)) && g_dev_count > 0) {
                    if (g_dev_cur + 1 < g_dev_count) g_dev_cur++;
                    else if (fresh_p & (1 << 1)) g_dev_cur = 0;
                }
                if (p & ((1 << 2) | (1 << 7) | (1 << 11))) {
                    if (g_dev_count > 0) {
                        strncpy(g_cur_path, g_devices[g_dev_cur].path, sizeof(g_cur_path) - 1);
                        g_entry_cur = 0; g_entry_scroll = 0;
                        reload_files();
                    }
                    g_focus = 0;
                }
                if (p & ((1 << 3) | (1 << 6))) g_focus = 0;
            } else {
                int step = fast_scroll ? VISIBLE_ROWS : 1;
                if ((p & (1 << 0)) && g_entry_count > 0) {
                    if (g_entry_cur == 0 && (fresh_p & (1 << 0))) {
                        g_entry_cur = g_entry_count - 1;
                        g_entry_scroll = (g_entry_count > VISIBLE_ROWS) ? (g_entry_count - VISIBLE_ROWS) : 0;
                    } else if (g_entry_cur > 0) {
                        g_entry_cur -= step;
                        if (g_entry_cur < 0) g_entry_cur = 0;
                        if (g_entry_cur < g_entry_scroll) g_entry_scroll = g_entry_cur;
                    }
                }
                if ((p & (1 << 1)) && g_entry_count > 0) {
                    if (g_entry_cur == g_entry_count - 1 && (fresh_p & (1 << 1))) {
                        g_entry_cur = 0;
                        g_entry_scroll = 0;
                    } else if (g_entry_cur + 1 < g_entry_count) {
                        g_entry_cur += step;
                        if (g_entry_cur >= g_entry_count) g_entry_cur = g_entry_count - 1;
                        if (g_entry_cur >= g_entry_scroll + VISIBLE_ROWS) g_entry_scroll = g_entry_cur - VISIBLE_ROWS + 1;
                    }
                }
                if (p & (1 << 2)) {
                    if (g_games_mode) {
                        prepare_delete_installed_games();
                    } else if (g_saves_mode) {
                        resign_selected_hdd_saves();
                    } else if (g_entry_count > 0) {
                        if (g_entries[g_entry_cur].is_dir) {
                            char next[MAX_PATH_LEN];
                            size_t pl = strlen(g_cur_path);
                            snprintf(next, sizeof(next), (pl > 0 && g_cur_path[pl - 1] == '/') ? "%s%s" : "%s/%s",
                                     g_cur_path, g_entries[g_entry_cur].name);
                            strncpy(g_cur_path, next, sizeof(g_cur_path) - 1);
                            g_entry_cur = 0; g_entry_scroll = 0;
                            reload_files();
                        } else if (has_ext(g_entries[g_entry_cur].name, ".pkg")) {
                            prepare_pkg_install_dialog(count_selected_entries() > 0 ? 1 : 0);
                        }
                    }
                }
                if (p & (1 << 3)) {
                    size_t len = strlen(g_cur_path);
                    if (len > 1 && g_cur_path[len - 1] == '/') g_cur_path[len - 1] = '\0';
                    char *sl = strrchr(g_cur_path, '/');
                    if (sl && sl != g_cur_path) {
                        if (*(sl - 1) == ':') *(sl + 1) = '\0';
                        else *sl = '\0';
                        g_entry_cur = 0; g_entry_scroll = 0;
                        reload_files();
                    }
                }
                if (p & (1 << 4)) {
                    if (g_entry_count > 0) {
                        FileEntry *fe = &g_entries[g_entry_cur];
                        fe->selected ^= 1;
                        if (g_games_mode) {
                            ensure_game_size_computed(g_entry_cur);
                        } else if (fe->selected && fe->is_dir && fe->size == 0 && !g_saves_mode) {
                            /* Ambil ukuran dari tag nama folder [X,XX GB] secara instan (0 ms, tanpa lag scan USB!) */
                            uint64_t tagged = parse_size_from_name(fe->name);
                            if (tagged > 0) fe->size = tagged;
                        }
                        if (g_entry_cur + 1 < g_entry_count) g_entry_cur++;
                        if (g_entry_cur >= g_entry_scroll + VISIBLE_ROWS) g_entry_scroll = g_entry_cur - VISIBLE_ROWS + 1;
                    }
                }
                if (p & (1 << 5)) { g_focus = 2; g_menu_cur = g_games_mode ? 6 : ((g_clip_count > 0) ? 8 : 0); }
                if (p & (1 << 7)) open_hdd_health_modal();
                if (p & (1 << 12)) cycle_sort_mode();
                if (p & ((1 << 6) | (1 << 10))) g_focus = 1;
            }
        }

        time_t nt = time(NULL);
        struct tm *tmv = localtime(&nt);
        if (tmv && tmv->tm_min != last_min) { last_min = tmv->tm_min; dirty = 1; }

        /* Zero-lag cover loader: hanya decode 1 cover setelah tombol berhenti >= 250 ms agar scroll 60 FPS tanpa lag! */
        if (!dirty && g_focus == 0 && !g_xmb_open && !btn && g_entry_count > 0 && (t - last_input_ms) >= 250ULL) {
            for (int i = g_entry_scroll; i < g_entry_scroll + VISIBLE_ROWS && i < g_entry_count; i++) {
                char ck[MAX_PATH_LEN], cp[MAX_PATH_LEN], ct[16];
                int cdir = 0, cached = 0;
                if (!build_entry_cover_info(i, ck, sizeof(ck), cp, sizeof(cp), ct, sizeof(ct), &cdir)) continue;
                gfx_peek_cover(ck, &cached);
                if (!cached) {
                    if (gfx_load_cover_item(ck, cp, ct, cdir) != NULL) dirty = 1;
                    break;
                }
            }
        }

        if (dirty) {
            draw_main_ui();
            gfx_flip();
            dirty = 0;
        } else {
            /* Wajib tetap flip RSX di VSync agar tombol logo PS (In-Game XMB) tidak pernah ngehang! */
            gfx_flip_idle();
        }
    }

    fs_ntfs_unmount_all();
    fs_exfat_unmount_all();
    ntfsro_unmount_all();
    gfx_shutdown();
    ioPadEnd();
    return 0;
}
