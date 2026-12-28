#include <errno.h>
#include "fs_ops.h"
#include "ps3_ntfs_ro.h"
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
#include <lv2/sysfs.h>
#include <sys/thread.h>
#include <sys/event_queue.h>
static inline s32 ps3_lv2_link(const char *oldp, const char *newp) {
    lv2syscall2(810, (u64)oldp, (u64)newp);
    return_to_user_prog(s32);
}
static inline s32 ps3_lv2_unmount(const char *devp) {
    lv2syscall3(838, (u64)devp, 0, 0);
    return_to_user_prog(s32);
}
#endif

#ifdef USE_NTFS
#include "ntfs.h"
static ntfs_md *g_ntfs_mounts = NULL;
static int      g_ntfs_count  = 0;
#endif

#ifdef USE_EXFAT
#include "fatfs/ff.h"
#if defined(__has_include)
#  if __has_include("fatfs/fflib.h")
#    include "fatfs/fflib.h"
#  else
extern int fflib_init(void);
extern int fflib_attach(int id, uint64_t dev_id, int nowait);
extern int fflib_detach(int id);
#  endif
#else
extern int fflib_init(void);
extern int fflib_attach(int id, uint64_t dev_id, int nowait);
extern int fflib_detach(int id);
#endif
#define MAX_EXFAT_MOUNTS 8
typedef struct {
    int   active;
    int   port;
    char  name[16];
    char  ff_drv[8];
    FATFS fs;
} ExfatMount;
static ExfatMount g_exfat_mounts[MAX_EXFAT_MOUNTS];
static int        g_exfat_count = 0;
static int        g_fflib_ready = 0;

static inline uint64_t exfat_usb_dev_id(int port) {
    return (port < 6) ? (0x10300000000000AULL + (uint64_t)port)
                      : (0x10300000000001FULL + (uint64_t)(port - 6));
}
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

static int is_split_cont_with_first(const char *path, int allow_numeric_split) {
    if (!is_split_iso_cont(path)) return 0;
    const char *dot = strrchr(path, '.');
    if (!dot) return 0;
    const char *ext = dot + 1;
    size_t elen = strlen(ext);
    int is_666 = (elen == 5 && strncmp(ext, "666", 3) == 0);
    /* Di dalam folder game FAT32 (/dev_hdd0/game), hanya file .666xx (PS3Splitter/OpenSplit)
     * atau *.iso.x yang merupakan split part; file aset biasa seperti map.1 / sound.02 JANGAN di-stat! */
    if (!is_666 && !allow_numeric_split) {
        size_t blen = (size_t)(dot - path);
        if (blen < 4 || strncasecmp(dot - 4, ".iso", 4) != 0) return 0;
    }
    size_t base_len = (size_t)(dot - path);
    if (base_len >= MAX_PATH_LEN - 8) return 0;
    char first_path[MAX_PATH_LEN];
    memcpy(first_path, path, base_len);
    if (is_666) {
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

static int g_ntfs_last_rc = 0;
static int g_ntfs_last_err = 0;

int fs_ntfs_mount_all(void) {
#ifdef USE_NTFS
    fs_ntfs_unmount_all();
    g_ntfs_last_rc = 0;
    g_ntfs_last_err = 0;
    /* 3 tahap mount:
     * 1) RW + RECOVER (standar)
     * 2) RW tanpa RECOVER (melewati $LogFile v2.0 Windows 10/11 yang sering ditolak libntfs_ext)
     * 3) READ-ONLY tanpa RECOVER (ala mmCM PFS Driver untuk partisi dirty/Fast Startup) */
    static const uint32_t mount_flags[3] = {
        NTFS_DEFAULT | NTFS_RECOVER,
        NTFS_DEFAULT,
        NTFS_DEFAULT | NTFS_READ_ONLY
    };
    for (int pass = 0; pass < 3; pass++) {
        if (pass == 1) usleep(250000U);
        errno = 0;
        int rc = ntfsMountAll(&g_ntfs_mounts, mount_flags[pass]);
        g_ntfs_last_rc  = rc;
        g_ntfs_last_err = errno;
        if (rc > 0) {
            g_ntfs_count = rc;
            return g_ntfs_count;
        }
        if (g_ntfs_mounts) { free(g_ntfs_mounts); g_ntfs_mounts = NULL; }
        g_ntfs_count = 0;
    }
    return 0;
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

int fs_ntfs_unmount_one(const char *mount_name) {
#ifdef USE_NTFS
    if (!mount_name || !mount_name[0] || !g_ntfs_mounts || g_ntfs_count <= 0) return -1;
    char target[48];
    const char *p = (mount_name[0] == '/') ? (mount_name + 1) : mount_name;
    size_t j = 0;
    while (p[j] && p[j] != ':' && p[j] != '/' && j + 1 < sizeof(target)) {
        target[j] = p[j];
        j++;
    }
    target[j] = '\0';

    for (int i = 0; i < g_ntfs_count; i++) {
        if (strcasecmp(g_ntfs_mounts[i].name, target) == 0) {
            ntfsUnmount(g_ntfs_mounts[i].name, 1);
            for (int k = i; k + 1 < g_ntfs_count; k++) {
                g_ntfs_mounts[k] = g_ntfs_mounts[k + 1];
            }
            g_ntfs_count--;
            if (g_ntfs_count == 0) {
                free(g_ntfs_mounts);
                g_ntfs_mounts = NULL;
            }
            return 0;
        }
    }
#else
    (void)mount_name;
#endif
    return -1;
}

int fs_eject_fat32_usb(const char *dev_path) {
    if (!dev_path || strncmp(dev_path, "/dev_usb", 8) != 0) return -1;
#ifdef __lv2ppu__
    /* Lepas mount FAT32 secara bersih via LV2 syscall 838 (sys_fs_unmount) */
    char clean[32];
    snprintf(clean, sizeof(clean), "%.31s", dev_path);
    size_t len = strlen(clean);
    if (len > 1 && clean[len - 1] == '/') clean[len - 1] = '\0';
    usleep(120000);
    int rc = ps3_lv2_unmount(clean);
    return rc;
#else
    return 0;
#endif
}

int fs_eject_all_usb(int *ntfs_done, int *fat32_done) {
    int n_cnt = fs_get_ntfs_count() + fs_get_exfat_count() + ntfsro_get_count();
    fs_ntfs_unmount_all();
    fs_exfat_unmount_all();
    ntfsro_unmount_all();
    if (ntfs_done) *ntfs_done = n_cnt;

    int f_cnt = 0;
    for (int u = 0; u < 8; u++) {
        char pth[32];
        snprintf(pth, sizeof(pth), "/dev_usb00%d", u);
        if (fs_path_exists(pth)) {
            fs_eject_fat32_usb(pth);
            f_cnt++;
        }
    }
    if (fat32_done) *fat32_done = f_cnt;
    return n_cnt + f_cnt;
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

int fs_is_exfat_path(const char *path) {
    if (!path) return 0;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    return (strncasecmp(p, "exfat", 5) == 0 && p[5] >= '0' && p[5] <= '7' && p[6] == ':') ? 1 : 0;
}

int fs_exfat_resolve_path(const char *path, char *ff_out, size_t out_len) {
#ifdef USE_EXFAT
    if (!fs_is_exfat_path(path) || !ff_out || out_len < 4) return -1;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    int idx = p[5] - '0';
    if (idx < 0 || idx >= g_exfat_count || !g_exfat_mounts[idx].active) return -1;
    const char *rest = p + 7; /* after "exfatN:" */
    if (*rest == '/') rest++;
    if (*rest) snprintf(ff_out, out_len, "%s/%s", g_exfat_mounts[idx].ff_drv, rest);
    else       snprintf(ff_out, out_len, "%s/", g_exfat_mounts[idx].ff_drv);
    return 0;
#else
    (void)path; (void)ff_out; (void)out_len;
    return -1;
#endif
}

void fs_exfat_unmount_all(void) {
#ifdef USE_EXFAT
    for (int i = 0; i < MAX_EXFAT_MOUNTS; i++) {
        if (g_exfat_mounts[i].active) {
            f_mount(NULL, g_exfat_mounts[i].ff_drv, 0);
            fflib_detach(g_exfat_mounts[i].port);
            g_exfat_mounts[i].active = 0;
        }
    }
    g_exfat_count = 0;
#endif
}

int fs_exfat_unmount_one(const char *mount_name) {
#ifdef USE_EXFAT
    if (!mount_name || !mount_name[0]) return -1;
    const char *p = (mount_name[0] == '/') ? (mount_name + 1) : mount_name;
    char target[32];
    size_t j = 0;
    while (p[j] && p[j] != ':' && p[j] != '/' && j + 1 < sizeof(target)) {
        target[j] = p[j]; j++;
    }
    target[j] = '\0';
    for (int i = 0; i < g_exfat_count; i++) {
        if (g_exfat_mounts[i].active && strcasecmp(g_exfat_mounts[i].name, target) == 0) {
            f_mount(NULL, g_exfat_mounts[i].ff_drv, 0);
            fflib_detach(g_exfat_mounts[i].port);
            for (int k = i; k + 1 < g_exfat_count; k++) {
                g_exfat_mounts[k] = g_exfat_mounts[k + 1];
                snprintf(g_exfat_mounts[k].name, sizeof(g_exfat_mounts[k].name), "exfat%d", k);
            }
            g_exfat_count--;
            g_exfat_mounts[g_exfat_count].active = 0;
            return 0;
        }
    }
#else
    (void)mount_name;
#endif
    return -1;
}

static int lv2_count_usb_storage(void) {
#ifdef __lv2ppu__
    int n = 0;
    uint8_t devinfo[128] __attribute__((aligned(16)));
    for (int port = 0; port < MAX_EXFAT_MOUNTS; port++) {
        memset(devinfo, 0, sizeof(devinfo));
        lv2syscall2(609, exfat_usb_dev_id(port), (u64)devinfo);
        if ((s32)p1 == 0) n++;
    }
    return n;
#else
    return 0;
#endif
}

int fs_exfat_mount_all(void) {
#if defined(USE_EXFAT) && defined(__lv2ppu__)
    fs_exfat_unmount_all();
    /* Jika NTFS sudah ter-mount dan hanya ada <= 1 perangkat USB aktif,
     * jangan sentuh handle sys_storage agar koneksi libntfs_ext tetap 100% stabil! */
    if (fs_get_ntfs_count() > 0 && lv2_count_usb_storage() <= 1) {
        return 0;
    }
    if (!g_fflib_ready) {
        fflib_init();
        g_fflib_ready = 1;
    }
    for (int port = 0; port < MAX_EXFAT_MOUNTS && g_exfat_count < MAX_EXFAT_MOUNTS; port++) {
        /* Lewati port yang sudah di-mount native FAT32 (/dev_usb00x) agar tidak duplikat */
        char fat_p[24];
        snprintf(fat_p, sizeof(fat_p), "/dev_usb00%d", port);
        sysFSStat fst;
        if (sysLv2FsStat(fat_p, &fst) == 0) continue;

        /* Cek cepat via syscall 609 (tanpa buka handle) apakah port benar-benar terisi */
        uint8_t devinfo[128] __attribute__((aligned(16)));
        memset(devinfo, 0, sizeof(devinfo));
        {
            lv2syscall2(609, exfat_usb_dev_id(port), (u64)devinfo);
            if ((s32)p1 != 0) continue;
        }

        if (fflib_attach(port, exfat_usb_dev_id(port), 1) != FR_OK) continue;
        ExfatMount *m = &g_exfat_mounts[g_exfat_count];
        memset(m, 0, sizeof(*m));
        m->port = port;
        snprintf(m->ff_drv, sizeof(m->ff_drv), "%d:", port);
        if (f_mount(&m->fs, m->ff_drv, 1) == FR_OK) {
            /* Terima exFAT (MBR/GPT) maupun FAT32-on-GPT yang tidak di-mount OS PS3 */
            m->active = 1;
            snprintf(m->name, sizeof(m->name), "exfat%d", g_exfat_count);
            g_exfat_count++;
        } else {
            f_mount(NULL, m->ff_drv, 0);
            fflib_detach(port);
        }
    }
    return g_exfat_count;
#else
    return 0;
#endif
}

void fs_get_usb_diag(char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    out[0] = '\0';
#ifdef __lv2ppu__
    uint8_t devinfo[128] __attribute__((aligned(16)));
    uint8_t sec0[4096] __attribute__((aligned(16)));
    for (int port = 0; port < MAX_EXFAT_MOUNTS; port++) {
        uint64_t dev_id = exfat_usb_dev_id(port);
        memset(devinfo, 0, sizeof(devinfo));
        lv2syscall2(609, dev_id, (u64)devinfo);
        if ((s32)p1 != 0) continue;

        uint32_t sec_sz = 512;
        memcpy(&sec_sz, devinfo + 0x30, 4);
        u32 h = 0;
        s32 rc_open = -1;
        { lv2syscall4(600, dev_id, 0, (u64)&h, 0); rc_open = (s32)p1; }
        if (rc_open != 0) {
            snprintf(out, out_len, "USB%d: %uB open=%d ntfs=%d", port, (unsigned)sec_sz, (int)rc_open, g_ntfs_last_rc);
            return;
        }
        memset(sec0, 0, sizeof(sec0));
        u32 nr = 0;
        s32 rc_rd = -1;
        { lv2syscall7(602, h, 0, 0, 1, (u64)sec0, (u64)&nr, 0); rc_rd = (s32)p1; }
        if (rc_rd != 0 || nr == 0) {
            lv2syscall1(601, h);
            snprintf(out, out_len, "USB%d: %uB rd=%d err=%d", port, (unsigned)sec_sz, (int)rc_rd, g_ntfs_last_err);
            return;
        }
        uint8_t  ptype = 0;
        uint32_t lba_start = 0;
        for (int e = 0; e < 4; e++) {
            const uint8_t *pe = sec0 + 446 + e * 16;
            if (pe[4] != 0) {
                ptype = pe[4];
                lba_start = (uint32_t)pe[8] | ((uint32_t)pe[9] << 8) |
                            ((uint32_t)pe[10] << 16) | ((uint32_t)pe[11] << 24);
                break;
            }
        }
        int sig_ok = (sec0[510] == 0x55 && sec0[511] == 0xAA);
        char oem[9] = "?";
        unsigned cl_kb = 0;
        if (sig_ok && lba_start > 0) {
            uint8_t vbr[4096] __attribute__((aligned(16)));
            memset(vbr, 0, sizeof(vbr));
            u32 nr2 = 0;
            s32 rc_vbr = -1;
            { lv2syscall7(602, h, 0, (u64)lba_start, 1, (u64)vbr, (u64)&nr2, 0); rc_vbr = (s32)p1; }
            if (rc_vbr == 0 && nr2 > 0) {
                for (int k = 0; k < 8; k++) {
                    uint8_t c = vbr[3 + k];
                    oem[k] = (c >= 32 && c < 127) ? (char)c : ' ';
                }
                oem[8] = '\0';
                for (int k = 7; k >= 0 && oem[k] == ' '; k--) oem[k] = '\0';
                uint16_t bps = (uint16_t)vbr[11] | ((uint16_t)vbr[12] << 8);
                uint8_t  spc = vbr[13];
                if (bps >= 512 && spc > 0) {
                    if (spc <= 128) cl_kb = ((unsigned)bps * (unsigned)spc) / 1024U;
                    else            cl_kb = (bps * (1U << (256U - (unsigned)spc))) / 1024U;
                }
            }
        }
        { lv2syscall1(601, h); }
        snprintf(out, out_len, "USB%d:%uB %s p=%02X %s cl=%uK e=%d",
                 port, (unsigned)sec_sz, sig_ok ? "MBR" : "RAW",
                 (unsigned)ptype, oem[0] ? oem : "?", cl_kb, g_ntfs_last_err);
        return;
    }
    snprintf(out, out_len, "LV2 USB: tidak terdeteksi (ntfs=%d)", g_ntfs_last_rc);
#else
    snprintf(out, out_len, "ntfs=%d", g_ntfs_last_rc);
#endif
}

int fs_get_exfat_count(void) {
#ifdef USE_EXFAT
    return g_exfat_count;
#else
    return 0;
#endif
}

const char *fs_get_exfat_name(int index) {
#ifdef USE_EXFAT
    if (index >= 0 && index < g_exfat_count && g_exfat_mounts[index].active)
        return g_exfat_mounts[index].name;
#else
    (void)index;
#endif
    return NULL;
}

#ifdef USE_NTFS
static int is_ntfs_path(const char *path) {
    if (!path || ntfsro_is_path(path)) return 0;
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
    if (ntfsro_is_path(path)) {
        int is_d = 0; uint64_t sz = 0;
        if (ntfsro_stat(path, &is_d, &sz) != 0) return -1;
        if (size_out)   *size_out   = sz;
        if (is_dir_out) *is_dir_out = is_d;
        return 0;
    }
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        /* Root drive ("0:/") tidak diterima f_stat di FatFs, tapi selalu valid sebagai folder */
        size_t fl = strlen(fpath);
        if (fl <= 3 && fpath[fl - 1] == '/') {
            if (size_out)   *size_out   = 0;
            if (is_dir_out) *is_dir_out = 1;
            return 0;
        }
        if (fl > 3 && fpath[fl - 1] == '/') fpath[fl - 1] = '\0';
        FILINFO fno;
        if (f_stat(fpath, &fno) != FR_OK) return -1;
        if (size_out)   *size_out   = (uint64_t)fno.fsize;
        if (is_dir_out) *is_dir_out = (fno.fattrib & AM_DIR) ? 1 : 0;
        return 0;
    }
#endif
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

    if (ntfsro_is_path(path)) {
        NtfsRoDirEnt *tmp = (NtfsRoDirEnt *)malloc((size_t)max_entries * sizeof(NtfsRoDirEnt));
        if (!tmp) return 0;
        int n = ntfsro_list_dir(path, tmp, max_entries);
        for (int i = 0; i < n && count < max_entries; i++) {
            memset(&entries[count], 0, sizeof(FileEntry));
            strncpy(entries[count].name, tmp[i].name, sizeof(entries[count].name) - 1);
            entries[count].is_dir = tmp[i].is_dir;
            entries[count].size   = tmp[i].size;
            count++;
        }
        free(tmp);
        if (count > 1) qsort(entries, (size_t)count, sizeof(FileEntry), entry_cmp);
        return count;
    }

#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return 0;
        size_t fl = strlen(fpath);
        if (fl > 3 && fpath[fl - 1] == '/') fpath[fl - 1] = '\0';
        FDIR dir;
        if (f_opendir(&dir, fpath) != FR_OK) return 0;
        FILINFO fno;
        while (count < max_entries && f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (strcmp(fno.fname, ".") == 0 || strcmp(fno.fname, "..") == 0) continue;
            memset(&entries[count], 0, sizeof(FileEntry));
            strncpy(entries[count].name, fno.fname, sizeof(entries[count].name) - 1);
            entries[count].is_dir = (fno.fattrib & AM_DIR) ? 1 : 0;
            entries[count].size   = (uint64_t)fno.fsize;
            count++;
        }
        f_closedir(&dir);
        if (count > 1) qsort(entries, (size_t)count, sizeof(FileEntry), entry_cmp);
        return count;
    }
#endif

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
        if (dent.d_type == 1) {
            /* FS_TYPE_DIR: langsung tandai folder TANPA sysLv2FsStat (100x lebih cepat di USB FAT32!) */
            entries[count].is_dir = 1;
            entries[count].size   = 0;
        } else {
            char full[MAX_PATH_LEN];
            join_path(path, dent.d_name, full, sizeof(full));
            fs_stat_size(full, &entries[count].size, &entries[count].is_dir);
        }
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
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        if (fs_exfat_resolve_path(path, tmp, sizeof(tmp)) != 0) return -1;
        size_t tl = strlen(tmp);
        if (tl > 3 && tmp[tl - 1] == '/') tmp[tl - 1] = '\0';
        char *colon = strchr(tmp, ':');
        char *start = colon ? (colon + 2) : (tmp + 1);
        for (char *p = start; *p; p++) {
            if (*p == '/') { *p = '\0'; f_mkdir(tmp); *p = '/'; }
        }
        f_mkdir(tmp);
        return 0;
    }
#endif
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

int fs_count_tree_items(const char *path) {
    if (ntfsro_is_path(path)) {
        int is_d = 0;
        if (ntfsro_stat(path, &is_d, NULL) != 0) return 0;
        if (!is_d) return 1;
        int total = 1;
        NtfsRoDirEnt *ents = (NtfsRoDirEnt *)malloc(512U * sizeof(NtfsRoDirEnt));
        if (ents) {
            int n = ntfsro_list_dir(path, ents, 512);
            for (int i = 0; i < n; i++) {
                char child[MAX_PATH_LEN];
                join_path(path, ents[i].name, child, sizeof(child));
                total += ents[i].is_dir ? fs_count_tree_items(child) : 1;
            }
            free(ents);
        }
        return total;
    }
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return 0;
        size_t fl = strlen(fpath);
        if (fl > 3 && fpath[fl - 1] == '/') fpath[fl - 1] = '\0';
        int is_dir = 0;
        if (fs_stat_size(path, NULL, &is_dir) != 0) return 0;
        if (!is_dir) return 1;
        FDIR dir;
        if (f_opendir(&dir, fpath) != FR_OK) return 1;
        int total = 1;
        FILINFO fno;
        while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (strcmp(fno.fname, ".") == 0 || strcmp(fno.fname, "..") == 0) continue;
            if (fno.fattrib & AM_DIR) {
                char child[MAX_PATH_LEN]; join_path(path, fno.fname, child, sizeof(child));
                total += fs_count_tree_items(child);
            } else {
                total++;
            }
        }
        f_closedir(&dir);
        return total;
    }
#endif
#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        struct stat st;
        if (ps3ntfs_stat(npath, &st) != 0) return 0;
        if (!S_ISDIR(st.st_mode)) return 1;
        DIR_ITER *pdir = ps3ntfs_diropen(npath);
        if (!pdir) return 1;
        int total = 1;
        char fname[256]; struct stat cst;
        while (ps3ntfs_dirnext(pdir, fname, &cst) == 0) {
            if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
            if (S_ISDIR(cst.st_mode)) {
                char child[MAX_PATH_LEN]; join_path(npath, fname, child, sizeof(child));
                total += fs_count_tree_items(child);
            } else {
                total++;
            }
        }
        ps3ntfs_dirclose(pdir);
        return total;
    }
#endif
#ifdef __lv2ppu__
    s32 dfd = -1;
    if (sysLv2FsOpenDir(path, &dfd) != 0) {
        return fs_path_exists(path) ? 1 : 0;
    }
    int total = 1;
    sysFSDirent dent; u64 nread = 0;
    while (sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        if (dent.d_type == 1) {
            char child[MAX_PATH_LEN]; join_path(path, dent.d_name, child, sizeof(child));
            total += fs_count_tree_items(child);
        } else {
            total++;
        }
    }
    sysLv2FsCloseDir(dfd);
    return total;
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return 1;
    DIR *dir = opendir(path);
    if (!dir) return 1;
    int total = 1;
    struct dirent *dent = NULL;
    while ((dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN]; join_path(path, dent->d_name, child, sizeof(child));
        total += fs_count_tree_items(child);
    }
    closedir(dir);
    return total;
#endif
}

uint64_t fs_calc_dir_size_and_count(const char *path, int *item_count_out) {
    if (!path || !path[0]) return 0;
#ifdef __lv2ppu__
    s32 dfd = -1;
    if (sysLv2FsOpenDir(path, &dfd) != 0) {
        sysFSStat st;
        if (sysLv2FsStat(path, &st) == 0) {
            if (item_count_out) (*item_count_out)++;
            return (uint64_t)st.st_size;
        }
        return 0;
    }
    if (item_count_out) (*item_count_out)++;
    uint64_t total = 0;
    sysFSDirent dent;
    u64 nread = 0;
    while (sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN];
        join_path(path, dent.d_name, child, sizeof(child));
        if (dent.d_type == 1) {
            total += fs_calc_dir_size_and_count(child, item_count_out);
        } else {
            sysFSStat st;
            if (sysLv2FsStat(child, &st) == 0) total += (uint64_t)st.st_size;
            if (item_count_out) (*item_count_out)++;
        }
    }
    sysLv2FsCloseDir(dfd);
    return total;
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) {
        if (item_count_out) (*item_count_out)++;
        return (uint64_t)st.st_size;
    }
    DIR *dir = opendir(path);
    if (!dir) return 0;
    if (item_count_out) (*item_count_out)++;
    uint64_t total = 0;
    struct dirent *dent = NULL;
    while ((dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN];
        join_path(path, dent->d_name, child, sizeof(child));
        total += fs_calc_dir_size_and_count(child, item_count_out);
    }
    closedir(dir);
    return total;
#endif
}

int fs_delete_recursive_cb(const char *path, int *done_cnt, int total_est,
                           DeleteProgressCallback on_del, void *userdata) {
    const char *sl = strrchr(path, '/');
    const char *base = sl ? (sl + 1) : path;

#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        size_t fl = strlen(fpath);
        if (fl > 3 && fpath[fl - 1] == '/') fpath[fl - 1] = '\0';
        int is_dir = 0;
        if (fs_stat_size(path, NULL, &is_dir) != 0) return -1;
        if (!is_dir) {
            int r = (f_unlink(fpath) == FR_OK) ? 0 : -1;
            int cur = done_cnt ? ++(*done_cnt) : 1;
            if (on_del) on_del(cur, total_est, base, userdata);
            return r;
        }
        FDIR dir;
        if (f_opendir(&dir, fpath) != FR_OK) return -1;
        FILINFO fno;
        while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (strcmp(fno.fname, ".") == 0 || strcmp(fno.fname, "..") == 0) continue;
            char child[MAX_PATH_LEN]; join_path(path, fno.fname, child, sizeof(child));
            if (fno.fattrib & AM_DIR) {
                fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
            } else {
                char cf[MAX_PATH_LEN];
                if (fs_exfat_resolve_path(child, cf, sizeof(cf)) == 0) f_unlink(cf);
                int cur = done_cnt ? ++(*done_cnt) : 1;
                if (on_del) on_del(cur, total_est, fno.fname, userdata);
            }
        }
        f_closedir(&dir);
        int r = (f_unlink(fpath) == FR_OK) ? 0 : -1;
        int cur = done_cnt ? ++(*done_cnt) : 1;
        if (on_del) on_del(cur, total_est, base, userdata);
        return r;
    }
#endif

#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char npath[MAX_PATH_LEN]; ntfs_norm(path, npath, sizeof(npath));
        struct stat st;
        if (ps3ntfs_stat(npath, &st) != 0) return -1;
        if (!S_ISDIR(st.st_mode)) {
            int r = ps3ntfs_unlink(npath);
            int cur = done_cnt ? ++(*done_cnt) : 1;
            if (on_del) on_del(cur, total_est, base, userdata);
            return r;
        }
        DIR_ITER *pdir = ps3ntfs_diropen(npath);
        if (!pdir) return -1;
        char fname[256]; struct stat cst;
        while (ps3ntfs_dirnext(pdir, fname, &cst) == 0) {
            if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
            char child[MAX_PATH_LEN]; join_path(npath, fname, child, sizeof(child));
            if (S_ISDIR(cst.st_mode)) {
                fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
            } else {
                ps3ntfs_unlink(child);
                int cur = done_cnt ? ++(*done_cnt) : 1;
                if (on_del) on_del(cur, total_est, fname, userdata);
            }
        }
        ps3ntfs_dirclose(pdir);
        int r = ps3ntfs_unlink(npath);
        int cur = done_cnt ? ++(*done_cnt) : 1;
        if (on_del) on_del(cur, total_est, base, userdata);
        return r;
    }
#endif

#ifdef __lv2ppu__
    s32 dfd = -1;
    if (sysLv2FsOpenDir(path, &dfd) != 0) {
        int r = sysLv2FsUnlink(path);
        int cur = done_cnt ? ++(*done_cnt) : 1;
        if (on_del) on_del(cur, total_est, base, userdata);
        return r;
    }
    sysFSDirent dent; u64 nread = 0;
    while (sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN]; join_path(path, dent.d_name, child, sizeof(child));
        if (dent.d_type == 1) {
            fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
        } else {
            sysLv2FsUnlink(child);
            int cur = done_cnt ? ++(*done_cnt) : 1;
            if (on_del) on_del(cur, total_est, dent.d_name, userdata);
        }
    }
    sysLv2FsCloseDir(dfd);
    int r = sysLv2FsRmdir(path);
    int cur = done_cnt ? ++(*done_cnt) : 1;
    if (on_del) on_del(cur, total_est, base, userdata);
    return r;
#else
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) {
        int r = unlink(path);
        int cur = done_cnt ? ++(*done_cnt) : 1;
        if (on_del) on_del(cur, total_est, base, userdata);
        return r;
    }
    DIR *dir = opendir(path);
    if (!dir) return -1;
    struct dirent *dent = NULL;
    while ((dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        char child[MAX_PATH_LEN]; join_path(path, dent->d_name, child, sizeof(child));
        fs_delete_recursive_cb(child, done_cnt, total_est, on_del, userdata);
    }
    closedir(dir);
    int r = rmdir(path);
    int cur = done_cnt ? ++(*done_cnt) : 1;
    if (on_del) on_del(cur, total_est, base, userdata);
    return r;
#endif
}

int fs_delete_recursive(const char *path) {
    return fs_delete_recursive_cb(path, NULL, 1, NULL, NULL);
}

static int add_file_task(const char *src_path, const char *dst_path, uint64_t known_sz,
                         CopyTask *tasks, int *task_count, int max_tasks,
                         uint64_t *total_bytes_out) {
    if (*task_count >= max_tasks) return -2;

    char src_base[MAX_PATH_LEN], dst_base[MAX_PATH_LEN];
    int dst_is_hdd = (strncmp(dst_path, "/dev_hdd0", 9) == 0);
#ifndef __lv2ppu__
    dst_is_hdd = 1;
#endif
    int split_fmt = is_split_iso_first(src_path, src_base, sizeof(src_base));
    if (dst_is_hdd && split_fmt > 0 && is_split_iso_first(dst_path, dst_base, sizeof(dst_base)) > 0) {
        uint64_t fsz = known_sz;
        if (fsz == 0) { int d = 0; fs_stat_size(src_path, &fsz, &d); }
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
            t->split_parts = (split_fmt << 16) | parts;
            *total_bytes_out += merged_sz;
            (*task_count)++;
            return 0;
        }
    }

    CopyTask *t = &tasks[*task_count];
    strncpy(t->src_path, src_path, MAX_PATH_LEN - 1); t->src_path[MAX_PATH_LEN - 1] = '\0';
    strncpy(t->dst_path, dst_path, MAX_PATH_LEN - 1); t->dst_path[MAX_PATH_LEN - 1] = '\0';
    t->file_size   = known_sz;
    t->split_parts = 0;
    *total_bytes_out += known_sz;
    (*task_count)++;
    return 0;
}

static int collect_dir_recursive(const char *src_path, const char *dst_path,
                                 CopyTask *tasks, int *task_count, int max_tasks,
                                 uint64_t *total_bytes_out) {
    if (ntfsro_is_path(src_path)) {
        NtfsRoDirEnt *ents = (NtfsRoDirEnt *)malloc(512U * sizeof(NtfsRoDirEnt));
        if (!ents) return -1;
        int n = ntfsro_list_dir(src_path, ents, 512);
        for (int i = 0; i < n && *task_count < max_tasks; i++) {
            char cs[MAX_PATH_LEN], cd[MAX_PATH_LEN];
            join_path(src_path, ents[i].name, cs, sizeof(cs));
            join_path(dst_path, ents[i].name, cd, sizeof(cd));
            if (ents[i].is_dir) {
                collect_dir_recursive(cs, cd, tasks, task_count, max_tasks, total_bytes_out);
            } else {
                uint64_t fsz = ents[i].size;
                if (fsz == 0) ntfsro_stat(cs, NULL, &fsz);
                add_file_task(cs, cd, fsz, tasks, task_count, max_tasks, total_bytes_out);
            }
        }
        free(ents);
        return 0;
    }
#ifdef USE_EXFAT
    if (fs_is_exfat_path(src_path)) {
        char fsrc[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(src_path, fsrc, sizeof(fsrc)) != 0) return -1;
        size_t fl = strlen(fsrc);
        if (fl > 3 && fsrc[fl - 1] == '/') fsrc[fl - 1] = '\0';
        FDIR dir;
        if (f_opendir(&dir, fsrc) != FR_OK) return -1;
        FILINFO fno;
        while (*task_count < max_tasks && f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (strcmp(fno.fname, ".") == 0 || strcmp(fno.fname, "..") == 0) continue;
            char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
            join_path(src_path, fno.fname, next_src, sizeof(next_src));
            join_path(dst_path, fno.fname, next_dst, sizeof(next_dst));
            if (fno.fattrib & AM_DIR) {
                collect_dir_recursive(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
            } else {
                if (is_split_cont_with_first(next_src, strstr(dst_path, "/PS3ISO") != NULL)) continue;
                add_file_task(next_src, next_dst, (uint64_t)fno.fsize, tasks, task_count, max_tasks, total_bytes_out);
            }
        }
        f_closedir(&dir);
        return 0;
    }
#endif
#ifdef USE_NTFS
    if (is_ntfs_path(src_path)) {
        char nsrc[MAX_PATH_LEN]; ntfs_norm(src_path, nsrc, sizeof(nsrc));
        DIR_ITER *pdir = ps3ntfs_diropen(nsrc);
        if (!pdir) return -1;
        char fname[256]; struct stat cst;
        while (*task_count < max_tasks && ps3ntfs_dirnext(pdir, fname, &cst) == 0) {
            if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
            char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
            join_path(src_path, fname, next_src, sizeof(next_src));
            join_path(dst_path, fname, next_dst, sizeof(next_dst));
            if (S_ISDIR(cst.st_mode)) {
                collect_dir_recursive(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
            } else {
                if (is_split_cont_with_first(next_src, strstr(dst_path, "/PS3ISO") != NULL)) continue;
                add_file_task(next_src, next_dst, (uint64_t)cst.st_size, tasks, task_count, max_tasks, total_bytes_out);
            }
        }
        ps3ntfs_dirclose(pdir);
        return 0;
    }
#endif

#ifdef __lv2ppu__
    /* PS3 LV2 (FAT32 USB & HDD0): hindari sysLv2FsStat() O(N^2) di folder besar!
     * Gunakan dent.d_type langsung (1=dir, 2=file). Untuk file biasa di USB FAT32,
     * file_size dibaca instan O(1) via sysLv2FsFStat() saat file dibuka untuk copy! */
    int fast_usb_fat = (strncmp(src_path, "/dev_usb", 8) == 0);
    s32 dfd = -1;
    if (sysLv2FsOpenDir(src_path, &dfd) != 0) return -1;
    sysFSDirent dent; u64 nread = 0;
    while (*task_count < max_tasks && sysLv2FsReadDir(dfd, &dent, &nread) == 0 && nread > 0) {
        if (strcmp(dent.d_name, ".") == 0 || strcmp(dent.d_name, "..") == 0) continue;
        char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
        join_path(src_path, dent.d_name, next_src, sizeof(next_src));
        join_path(dst_path, dent.d_name, next_dst, sizeof(next_dst));
        if (dent.d_type == 1) {
            collect_dir_recursive(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
        } else if (dent.d_type == 2 && fast_usb_fat) {
            if (is_split_cont_with_first(next_src, strstr(dst_path, "/PS3ISO") != NULL)) continue;
            add_file_task(next_src, next_dst, 0, tasks, task_count, max_tasks, total_bytes_out);
        } else {
            uint64_t sz = 0; int isd = 0;
            if (fs_stat_size(next_src, &sz, &isd) != 0) continue;
            if (isd) {
                collect_dir_recursive(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
            } else {
                if (is_split_cont_with_first(next_src, strstr(dst_path, "/PS3ISO") != NULL)) continue;
                add_file_task(next_src, next_dst, sz, tasks, task_count, max_tasks, total_bytes_out);
            }
        }
    }
    sysLv2FsCloseDir(dfd);
    return 0;
#else
    DIR *dir = opendir(src_path);
    if (!dir) return -1;
    struct dirent *dent = NULL;
    while (*task_count < max_tasks && (dent = readdir(dir)) != NULL) {
        if (strcmp(dent->d_name, ".") == 0 || strcmp(dent->d_name, "..") == 0) continue;
        char next_src[MAX_PATH_LEN], next_dst[MAX_PATH_LEN];
        join_path(src_path, dent->d_name, next_src, sizeof(next_src));
        join_path(dst_path, dent->d_name, next_dst, sizeof(next_dst));
        uint64_t sz = 0; int isd = 0;
        if (fs_stat_size(next_src, &sz, &isd) != 0) continue;
        if (isd) {
            collect_dir_recursive(next_src, next_dst, tasks, task_count, max_tasks, total_bytes_out);
        } else {
            if (is_split_cont_with_first(next_src, strstr(dst_path, "/PS3ISO") != NULL)) continue;
            add_file_task(next_src, next_dst, sz, tasks, task_count, max_tasks, total_bytes_out);
        }
    }
    closedir(dir);
    return 0;
#endif
}

int fs_collect_copy_tasks(const char *src_path, const char *dst_path,
                          CopyTask *tasks, int *task_count, int max_tasks,
                          uint64_t *total_bytes_out) {
    uint64_t fsz = 0;
    int is_dir = 0;
    if (fs_stat_size(src_path, &fsz, &is_dir) != 0) return -1;
    if (!is_dir) {
        return add_file_task(src_path, dst_path, fsz, tasks, task_count, max_tasks, total_bytes_out);
    }
    return collect_dir_recursive(src_path, dst_path, tasks, task_count, max_tasks, total_bytes_out);
}

typedef struct {
    int use_ntfs;
    int use_exfat;
    int use_ntfsro;
    int fd;
    NtfsRoFile *ro;
#ifdef USE_EXFAT
    FIL *ff;
#endif
} DirectFile;

static int df_open_read(DirectFile *df, const char *path) {
    memset(df, 0, sizeof(*df));
    df->fd = -1;
    if (ntfsro_is_path(path)) {
        df->ro = ntfsro_open(path);
        if (!df->ro) return -1;
        df->use_ntfsro = 1;
        return 0;
    }
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        df->ff = (FIL *)malloc(sizeof(FIL));
        if (!df->ff) return -1;
        if (f_open(df->ff, fpath, FA_READ) != FR_OK) {
            free(df->ff); df->ff = NULL; return -1;
        }
        df->use_exfat = 1;
        return 0;
    }
#endif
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
    memset(df, 0, sizeof(*df));
    df->fd = -1;
#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        df->ff = (FIL *)malloc(sizeof(FIL));
        if (!df->ff) return -1;
        if (f_open(df->ff, fpath, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
            free(df->ff); df->ff = NULL; return -1;
        }
        df->use_exfat = 1;
        return 0;
    }
#endif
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
    /* Hanya chmod di /dev_hdd0 (UFS2); FAT32 (/dev_usb) tidak punya permission UNIX dan
     * sysLv2FsChmod() di FAT32 memicu scan direktori O(N) ekstra di setiap file kecil! */
    if (strncmp(path, "/dev_hdd0", 9) == 0) {
        sysLv2FsChmod(path, 0777);
    }
    df->fd = (int)fd;
    return 0;
#else
    df->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    return (df->fd >= 0) ? 0 : -1;
#endif
}

static ssize_t df_read(DirectFile *df, void *buf, size_t len) {
    if (df->use_ntfsro && df->ro) {
        return (ssize_t)ntfsro_read(df->ro, buf, len);
    }
#ifdef USE_EXFAT
    if (df->use_exfat && df->ff) {
        UINT br = 0;
        if (f_read(df->ff, buf, (UINT)len, &br) != FR_OK) return -1;
        return (ssize_t)br;
    }
#endif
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
#ifdef USE_EXFAT
        if (df->use_exfat && df->ff) {
            UINT bw = 0;
            if (f_write(df->ff, buf + done, (UINT)(len - done), &bw) != FR_OK) return -1;
            n = (ssize_t)bw;
        } else
#endif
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
    if (df->use_ntfsro && df->ro) {
        ntfsro_close(df->ro);
        df->ro = NULL;
        df->use_ntfsro = 0;
        return;
    }
#ifdef USE_EXFAT
    if (df->use_exfat && df->ff) {
        f_close(df->ff);
        free(df->ff);
        df->ff = NULL;
        df->use_exfat = 0;
        return;
    }
#endif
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

#define RING_SLOTS       4
#define ASYNC_CHUNK_SIZE (2 * 1024 * 1024) /* 4 x 2 MB = 8 MB: minimalkan overhead cluster FAT32 + paralel penuh */

#ifdef __lv2ppu__
#define WR_CMD_WRITE 1ULL
#define WR_CMD_EXIT  2ULL

typedef struct {
    DirectFile        *volatile f_out;
    uint8_t           *buf[RING_SLOTS];
    sys_event_queue_t  q_write;
    sys_event_port_t   p_write;
    sys_event_queue_t  q_free;
    sys_event_port_t   p_free;
    volatile int       err;
} AsyncWriteCtx;

static void copy_writer_thread(void *arg) {
    AsyncWriteCtx *ctx = (AsyncWriteCtx *)arg;
    sys_event_t ev;
    for (;;) {
        if (sysEventQueueReceive(ctx->q_write, &ev, 0) != 0) break;
        if (ev.data_1 == WR_CMD_EXIT) break;
        if (ev.data_1 == WR_CMD_WRITE) {
            int slot = (int)ev.data_2;
            size_t len = (size_t)ev.data_3;
            if (!ctx->err && ctx->f_out && len > 0) {
                if (df_write_all(ctx->f_out, ctx->buf[slot], len) != 0) {
                    ctx->err = -4;
                }
            }
            sysEventPortSend(ctx->p_free, (u64)slot, 0, 0);
        }
    }
    sysThreadExit(0);
}
#endif

int fs_execute_copy_queue(const CopyTask *tasks, int task_count, uint64_t total_bytes,
                          ProgressCallback on_progress,
                          CancelCheckCallback check_cancel,
                          void *userdata,
                          CopySummary *summary_out,
                          char *err_out, size_t err_len) {
    if (err_out && err_len > 0) err_out[0] = '\0';
    if (summary_out) memset(summary_out, 0, sizeof(*summary_out));
    int verified_cnt = 0;

    size_t chunk_sz = ASYNC_CHUNK_SIZE;
    uint8_t *ring[RING_SLOTS] = { NULL, NULL, NULL, NULL };
    int ring_ok = 1;
    for (int r = 0; r < RING_SLOTS; r++) {
        ring[r] = (uint8_t *)memalign(64, chunk_sz);
        if (!ring[r]) { ring_ok = 0; break; }
    }
    if (!ring_ok) {
        for (int r = 0; r < RING_SLOTS; r++) { free(ring[r]); ring[r] = NULL; }
        chunk_sz = COPY_BUF_SIZE; /* Fallback 1 MB */
        ring[0] = (uint8_t *)memalign(64, chunk_sz);
        if (!ring[0]) {
            if (err_out) snprintf(err_out, err_len, "Memori buffer tidak cukup");
            return -1;
        }
    }

    CopyProgress prog;
    memset(&prog, 0, sizeof(prog));
    prog.total_files = task_count;
    prog.total_bytes = total_bytes;

#ifdef __lv2ppu__
    AsyncWriteCtx wctx;
    memset(&wctx, 0, sizeof(wctx));
    sys_ppu_thread_t wtid = 0;
    int async_ready = 0;
    if (ring_ok) {
        for (int r = 0; r < RING_SLOTS; r++) wctx.buf[r] = ring[r];
        sys_event_queue_attr_t qattr_w = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "NsvWrQ" };
        sys_event_queue_attr_t qattr_f = { SYS_EVENT_QUEUE_FIFO, SYS_EVENT_QUEUE_PPU, "NsvFrQ" };
        if (sysEventQueueCreate(&wctx.q_write, &qattr_w, SYS_EVENT_QUEUE_KEY_LOCAL, RING_SLOTS + 4) == 0) {
            if (sysEventQueueCreate(&wctx.q_free, &qattr_f, SYS_EVENT_QUEUE_KEY_LOCAL, RING_SLOTS + 4) == 0) {
                if (sysEventPortCreate(&wctx.p_write, SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
                    sysEventPortCreate(&wctx.p_free,  SYS_EVENT_PORT_LOCAL, SYS_EVENT_PORT_NO_NAME) == 0 &&
                    sysEventPortConnectLocal(wctx.p_write, wctx.q_write) == 0 &&
                    sysEventPortConnectLocal(wctx.p_free,  wctx.q_free)  == 0 &&
                    sysThreadCreate(&wtid, copy_writer_thread, &wctx, 992, 256 * 1024, THREAD_JOINABLE, "nasiva_wr") == 0) {
                    for (int r = 0; r < RING_SLOTS; r++) {
                        sysEventPortSend(wctx.p_free, (u64)r, 0, 0);
                    }
                    async_ready = 1;
                } else {
                    sysEventPortDestroy(wctx.p_write);
                    sysEventPortDestroy(wctx.p_free);
                    sysEventQueueDestroy(wctx.q_free, 0);
                    sysEventQueueDestroy(wctx.q_write, 0);
                }
            } else {
                sysEventQueueDestroy(wctx.q_write, 0);
            }
        }
    }
#endif

    double batch_start     = get_time_sec();
    double last_ui_time    = 0.0;
    double last_spd_time   = batch_start;
    uint64_t last_spd_bytes = 0;
    double last_spd_work   = 0.0;
    double ema_bps         = 0.0;
    double ema_work_bps    = 0.0;
    const double PER_FILE_WORK = 384.0 * 1024.0;
    int result = 0;
    char last_created_dir[MAX_PATH_LEN] = "";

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

        /* Cache fs_mkdir_p agar tidak mengulang syscall mkdir pada ribuan file di folder yang sama */
        char dst_parent[MAX_PATH_LEN];
        strncpy(dst_parent, task->dst_path, sizeof(dst_parent) - 1);
        dst_parent[sizeof(dst_parent) - 1] = '\0';
        char *last_sl = strrchr(dst_parent, '/');
        if (last_sl && last_sl != dst_parent) {
            *last_sl = '\0';
            if (strcmp(dst_parent, last_created_dir) != 0) {
                fs_mkdir_p(dst_parent);
                strncpy(last_created_dir, dst_parent, sizeof(last_created_dir) - 1);
                last_created_dir[sizeof(last_created_dir) - 1] = '\0';
            }
        }

        /* Update UI maksimal tiap 1.1 detik (atau file pertama) + hitung ulang speed/ETA & cek Cancel
         * agar copy ribuan file kecil tetap responsif dan kecepatan aktual selalu ter-update */
        double now0 = get_time_sec();
        if (i == 0 || (now0 - last_ui_time) >= 1.10) {
            if (i > 0) {
                double elapsed = now0 - batch_start;
                if (elapsed < 0.05) elapsed = 0.05;
                double avg_bps = (double)prog.total_copied / elapsed;
                double w_done  = (double)prog.total_copied + (double)prog.current_index * PER_FILE_WORK;
                double w_total = (double)prog.total_bytes  + (double)task_count * PER_FILE_WORK;
                double w_avg   = w_done / elapsed;
                double dt = now0 - last_spd_time;
                if (dt >= 0.25) {
                    double inst_bps = (double)(prog.total_copied - last_spd_bytes) / dt;
                    double inst_w   = (w_done - last_spd_work) / dt;
                    ema_bps      = (ema_bps > 1.0)      ? (0.65 * inst_bps + 0.35 * ema_bps)      : inst_bps;
                    ema_work_bps = (ema_work_bps > 1.0) ? (0.35 * inst_w   + 0.65 * ema_work_bps) : inst_w;
                    last_spd_time  = now0;
                    last_spd_bytes = prog.total_copied;
                    last_spd_work  = w_done;
                }
                double disp_bps = (ema_bps > 1.0) ? ema_bps : avg_bps;
                prog.speed_mbps = disp_bps / (1024.0 * 1024.0);
                double eta_rate = (ema_work_bps > 1.0) ? (0.35 * ema_work_bps + 0.65 * w_avg) : w_avg;
                if (eta_rate > 1.0 && w_total > w_done) {
                    prog.eta_seconds = (uint32_t)((w_total - w_done) / eta_rate);
                } else {
                    prog.eta_seconds = 0;
                }
                if (check_cancel) {
                    double t_p0 = get_time_sec();
                    int cancelled = check_cancel(userdata);
                    double t_p1 = get_time_sec();
                    if ((t_p1 - t_p0) > 0.5) {
                        double pdur = t_p1 - t_p0;
                        batch_start   += pdur;
                        file_start    += pdur;
                        last_spd_time += pdur;
                        now0           = t_p1;
                    }
                    if (cancelled) { prog.cancelled = 1; result = 1; break; }
                }
            }
            if (on_progress) on_progress(&prog, userdata);
            last_ui_time = now0;
        }

        DirectFile f_out;
        if (df_open_write(&f_out, task->dst_path) != 0) {
            if (err_out) snprintf(err_out, err_len, "Gagal buat file tujuan di HDD (cek folder/ruang)");
            result = -3; break;
        }

        int num_parts = (abs_parts >= 2) ? abs_parts : 1;
        DirectFile first_in;
        memset(&first_in, 0, sizeof(first_in));
        first_in.fd = -1;
        int first_in_opened = 0;
        if (num_parts == 1) {
            if (df_open_read(&first_in, task->src_path) != 0) {
                if (err_out) snprintf(err_out, err_len, "Gagal buka file sumber: %.80s", disp_name);
                df_close(&f_out);
                fs_delete_recursive(task->dst_path);
                result = -2; break;
            }
            first_in_opened = 1;
#ifdef __lv2ppu__
            if (prog.current_file_size == 0 && !first_in.use_ntfs && first_in.fd >= 0) {
                sysFSStat fst;
                if (sysLv2FsFStat((s32)first_in.fd, &fst) == 0) prog.current_file_size = (uint64_t)fst.st_size;
            }
#endif
        }

#ifdef __lv2ppu__
        /* File kecil <= 256 KB (PARAM.SFO, ICON0.PNG, LIC.DAT) ditulis langsung sinkron;
         * file besar / split-merge pakai 4x2MB async writer. */
        int use_async = (async_ready && (abs_parts >= 2 || prog.current_file_size > (256ULL * 1024ULL))) ? 1 : 0;
        if (use_async) {
            wctx.err   = 0;
            wctx.f_out = &f_out;
            __sync_synchronize();
        }
#endif

        for (int p = 0; p < num_parts; p++) {
            DirectFile f_in;
            if (p == 0 && first_in_opened) {
                f_in = first_in;
                first_in_opened = 0;
            } else {
                char cur_src[MAX_PATH_LEN];
                if (abs_parts >= 2 && split_fmt == 3)      snprintf(cur_src, sizeof(cur_src), "%s.666%02d", task->src_path, p);
                else if (abs_parts >= 2 && split_fmt == 2) snprintf(cur_src, sizeof(cur_src), "%s.%02d", task->src_path, p);
                else if (abs_parts >= 2 && split_fmt == 1) snprintf(cur_src, sizeof(cur_src), "%s.%d", task->src_path, p);
                else                                       snprintf(cur_src, sizeof(cur_src), "%s", task->src_path);

                if (df_open_read(&f_in, cur_src) != 0) {
                    if (err_out) snprintf(err_out, err_len, "Gagal buka part %d: %.80s", p, disp_name);
                    result = -2; break;
                }
            }

            ssize_t nread = 0;
            for (;;) {
#ifdef __lv2ppu__
                if (use_async) {
                    sys_event_t fev;
                    if (sysEventQueueReceive(wctx.q_free, &fev, 0) != 0) {
                        result = -4; break;
                    }
                    int slot = (int)fev.data_1;
                    if (wctx.err) {
                        sysEventPortSend(wctx.p_free, (u64)slot, 0, 0);
                        if (err_out) snprintf(err_out, err_len, "Gagal menulis ke HDD (ruang penuh / I/O error)");
                        result = wctx.err; break;
                    }
                    nread = df_read(&f_in, wctx.buf[slot], chunk_sz);
                    if (nread <= 0) {
                        sysEventPortSend(wctx.p_free, (u64)slot, 0, 0);
                        break;
                    }
                    sysEventPortSend(wctx.p_write, WR_CMD_WRITE, (u64)slot, (u64)nread);
                } else
#endif
                {
                    nread = df_read(&f_in, ring[0], chunk_sz);
                    if (nread <= 0) break;
                    if (df_write_all(&f_out, ring[0], (size_t)nread) != 0) {
                        if (err_out) snprintf(err_out, err_len, "Gagal menulis ke HDD (ruang penuh / I/O error)");
                        result = -4; break;
                    }
                }

                prog.current_file_copied += (uint64_t)nread;
                prog.total_copied        += (uint64_t)nread;

                double now = get_time_sec();
                if ((now - last_ui_time) >= 1.10) {
                    double elapsed = now - batch_start;
                    if (elapsed < 0.05) elapsed = 0.05;
                    double avg_bps = (double)prog.total_copied / elapsed;
                    double w_done  = (double)prog.total_copied + (double)prog.current_index * PER_FILE_WORK;
                    double w_total = (double)prog.total_bytes  + (double)task_count * PER_FILE_WORK;
                    double w_avg   = w_done / elapsed;
                    double dt = now - last_spd_time;
                    if (dt >= 0.25) {
                        double inst_bps = (double)(prog.total_copied - last_spd_bytes) / dt;
                        double inst_w   = (w_done - last_spd_work) / dt;
                        ema_bps      = (ema_bps > 1.0)      ? (0.65 * inst_bps + 0.35 * ema_bps)      : inst_bps;
                        ema_work_bps = (ema_work_bps > 1.0) ? (0.35 * inst_w   + 0.65 * ema_work_bps) : inst_w;
                        last_spd_time  = now;
                        last_spd_bytes = prog.total_copied;
                        last_spd_work  = w_done;
                    }
                    double disp_bps = (ema_bps > 1.0) ? ema_bps : avg_bps;
                    prog.speed_mbps = disp_bps / (1024.0 * 1024.0);
                    double eta_rate = (ema_work_bps > 1.0) ? (0.35 * ema_work_bps + 0.65 * w_avg) : w_avg;
                    if (eta_rate > 1.0 && w_total > w_done) {
                        prog.eta_seconds = (uint32_t)((w_total - w_done) / eta_rate);
                    } else {
                        prog.eta_seconds = 0;
                    }
                    if (check_cancel) {
                        double t_p0 = get_time_sec();
                        int cancelled = check_cancel(userdata);
                        double t_p1 = get_time_sec();
                        if ((t_p1 - t_p0) > 0.5) {
                            double pdur = t_p1 - t_p0;
                            batch_start   += pdur;
                            file_start    += pdur;
                            last_spd_time += pdur;
                            now            = t_p1;
                        }
                        if (cancelled) { prog.cancelled = 1; result = 1; break; }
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

#ifdef __lv2ppu__
        if (use_async) {
            /* Tahan SEMUA RING_SLOTS token di array lokal sampai seluruh slot selesai ditulis
             * oleh copy_writer_thread, baru lepaskan f_out dan kembalikan token ke q_free. */
            int held[RING_SLOTS];
            int got = 0;
            while (got < RING_SLOTS) {
                sys_event_t fev;
                if (sysEventQueueReceive(wctx.q_free, &fev, 0) != 0) break;
                held[got++] = (int)fev.data_1;
            }
            wctx.f_out = NULL;
            __sync_synchronize();
            for (int k = 0; k < got; k++) {
                sysEventPortSend(wctx.p_free, (u64)held[k], 0, 0);
            }
            if (result == 0 && wctx.err != 0) {
                if (err_out) snprintf(err_out, err_len, "Gagal menulis ke HDD (ruang penuh / I/O error)");
                result = wctx.err;
            }
        }
#endif

        df_close(&f_out);
        if (prog.cancelled || result != 0) {
            fs_delete_recursive(task->dst_path);
            break;
        }

        if (task->file_size == 0 || prog.current_file_copied == task->file_size) {
            verified_cnt++;
        }

        if (summary_out && summary_out->count < MAX_COPY_SUMMARY) {
            CopySummaryItem *si = &summary_out->items[summary_out->count++];
            snprintf(si->name, sizeof(si->name), "%.250s", disp_name);
            si->size_bytes   = (task->file_size > 0) ? task->file_size : prog.current_file_copied;
            si->elapsed_sec  = (uint32_t)(get_time_sec() - file_start + 0.5);
            si->merged_parts = (abs_parts >= 2) ? abs_parts : 0;
        }
    }

    if (result == 0) {
        double tot_el = get_time_sec() - batch_start;
        uint64_t final_bytes = (prog.total_copied > total_bytes) ? prog.total_copied : total_bytes;
        if (summary_out) {
            summary_out->total_bytes    = final_bytes;
            summary_out->total_sec      = (uint32_t)(tot_el + 0.5);
            summary_out->avg_mbps       = (tot_el > 0.05) ? ((double)final_bytes / tot_el) / (1024.0 * 1024.0) : 0.0;
            summary_out->total_tasks    = task_count;
            summary_out->verified_files = verified_cnt;
        }
        if (on_progress) on_progress(&prog, userdata);
    }

#ifdef __lv2ppu__
    if (async_ready) {
        sysEventPortSend(wctx.p_write, WR_CMD_EXIT, 0, 0);
        u64 retval = 0;
        sysThreadJoin(wtid, &retval);
        sysEventPortDestroy(wctx.p_write);
        sysEventPortDestroy(wctx.p_free);
        sysEventQueueDestroy(wctx.q_free, 0);
        sysEventQueueDestroy(wctx.q_write, 0);
    }
#endif
    for (int r = 0; r < RING_SLOTS; r++) free(ring[r]);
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

/* =========================================================================
 * PARSER PARAM.SFO (Endian-Safe untuk PS3 Big-Endian) & MANAGER GAME TERPASANG
 * ========================================================================= */
static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int fs_read_param_sfo(const char *sfo_path, char *title_out, size_t title_len,
                      char *title_id_out, size_t id_len,
                      char *category_out, size_t cat_len) {
    if (title_out && title_len > 0)       title_out[0] = '\0';
    if (title_id_out && id_len > 0)       title_id_out[0] = '\0';
    if (category_out && cat_len > 0)      category_out[0] = '\0';

    size_t flen = 0;
    unsigned char *buf = fs_read_small_file(sfo_path, 65536, &flen);
    if (!buf) return -1;
    if (flen < 20 || buf[0] != 0x00 || buf[1] != 'P' || buf[2] != 'S' || buf[3] != 'F') {
        free(buf);
        return -1;
    }

    uint32_t key_tbl  = rd_le32(buf + 8);
    uint32_t data_tbl = rd_le32(buf + 12);
    uint32_t count    = rd_le32(buf + 16);
    if (count > 256 || key_tbl >= flen || data_tbl >= flen) {
        free(buf);
        return -1;
    }

    for (uint32_t i = 0; i < count; i++) {
        size_t off = 20 + (size_t)i * 16;
        if (off + 16 > flen) break;
        uint16_t k_off = rd_le16(buf + off + 0);
        uint32_t d_len = rd_le32(buf + off + 4);
        uint32_t d_off = rd_le32(buf + off + 12);

        if ((size_t)key_tbl + k_off >= flen) continue;
        if ((size_t)data_tbl + d_off >= flen) continue;

        const char *key = (const char *)(buf + key_tbl + k_off);
        const char *val = (const char *)(buf + data_tbl + d_off);
        size_t avail = flen - ((size_t)data_tbl + d_off);
        if (d_len > avail) d_len = (uint32_t)avail;

        if (strcmp(key, "TITLE") == 0 && title_out && title_len > 1) {
            size_t n = d_len < (title_len - 1) ? d_len : (title_len - 1);
            size_t j = 0;
            for (size_t k = 0; k < n && val[k] != '\0'; k++) {
                char ch = val[k];
                if (ch == '\r' || ch == '\n') ch = ' ';
                if (ch == ' ' && j > 0 && title_out[j - 1] == ' ') continue;
                title_out[j++] = ch;
            }
            title_out[j] = '\0';
        } else if (strcmp(key, "TITLE_ID") == 0 && title_id_out && id_len > 1) {
            size_t n = d_len < (id_len - 1) ? d_len : (id_len - 1);
            memcpy(title_id_out, val, n);
            title_id_out[n] = '\0';
        } else if (strcmp(key, "CATEGORY") == 0 && category_out && cat_len > 1) {
            size_t n = d_len < (cat_len - 1) ? d_len : (cat_len - 1);
            memcpy(category_out, val, n);
            category_out[n] = '\0';
        }
    }

    free(buf);
    return 0;
}

/* Cek apakah folder_name di /dev_hdd0/game berkaitan dengan title_id game:
 * 1) Cocok 9 karakter awal (misal BLES01807, BLES01807DATA, BLES01807_INSTALL)
 * 2) Cocok pasangan CFW2OFW / gamedata dengan region sama + 5 digit angka sama
 *    (misal NPEB01807 <-> BLES01807, NPEA00057 <-> BCES00057, NPUB31156 <-> BLUS31156)
 */
static int is_folder_related_to_tid(const char *folder_name, const char *tid) {
    if (!folder_name || !tid || strlen(tid) < 9) return 0;
    if (strcasecmp(folder_name, "NASIVA001") == 0) return 0; /* Jangan pernah hapus diri sendiri */
    if (strncasecmp(folder_name, tid, 9) == 0) return 1;

    /* Cek pasangan CFW2OFW: 4 huruf prefix PS3 + 5 digit sama + huruf region (index 2) sama */
    if (strlen(folder_name) >= 9) {
        char f_tid[10];
        if (extract_ps3_title_id(folder_name, f_tid)) {
            char reg_a = (char)toupper((unsigned char)tid[2]);
            char reg_b = (char)toupper((unsigned char)f_tid[2]);
            /* Region E=Europe, U=USA, J=Japan, A=Asia/JP, H=Asia */
            int same_reg = (reg_a == reg_b) ||
                           ((reg_a == 'A' || reg_a == 'H') && (reg_b == 'A' || reg_b == 'H'));
            if (same_reg && memcmp(tid + 4, f_tid + 4, 5) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

int fs_find_related_game_paths(const char *hdd_root, const InstalledGame *game,
                               char out_paths[][MAX_PATH_LEN], int max_paths) {
    if (!hdd_root || !game || max_paths <= 0) return 0;
    int cnt = 0;

    /* 1. Path utama game */
    if (game->main_path[0] && fs_path_exists(game->main_path)) {
        snprintf(out_paths[cnt++], MAX_PATH_LEN, "%s", game->main_path);
    }

    if (game->title_id[0] == '\0' || strlen(game->title_id) < 9) return cnt;

    /* 2. Cari semua folder gamedata / patch / cache terkait di <hdd_root>/game */
    char game_dir[MAX_PATH_LEN];
    join_path(hdd_root, "game", game_dir, sizeof(game_dir));
    FileEntry *entries = (FileEntry *)calloc(MAX_ENTRIES, sizeof(FileEntry));
    if (entries) {
        int ec = fs_list_dir(game_dir, entries, MAX_ENTRIES);
        for (int i = 0; i < ec && cnt < max_paths; i++) {
            if (!entries[i].is_dir) continue;
            if (!is_folder_related_to_tid(entries[i].name, game->title_id)) continue;
            char full[MAX_PATH_LEN];
            join_path(game_dir, entries[i].name, full, sizeof(full));
            int dup = 0;
            for (int k = 0; k < cnt; k++) {
                if (strcmp(out_paths[k], full) == 0) { dup = 1; break; }
            }
            if (!dup) snprintf(out_paths[cnt++], MAX_PATH_LEN, "%s", full);
        }
        free(entries);
    }

    /* 3. Cek cache cover / data webMAN di <hdd_root>/tmp/wmtmp jika ada */
    char wm_dir[MAX_PATH_LEN];
    join_path(hdd_root, "tmp/wmtmp", wm_dir, sizeof(wm_dir));
    if (fs_path_exists(wm_dir) && cnt < max_paths) {
        FileEntry *we = (FileEntry *)calloc(256, sizeof(FileEntry));
        if (we) {
            int wc = fs_list_dir(wm_dir, we, 256);
            for (int i = 0; i < wc && cnt < max_paths; i++) {
                if (strncasecmp(we[i].name, game->title_id, 9) == 0) {
                    char full[MAX_PATH_LEN];
                    join_path(wm_dir, we[i].name, full, sizeof(full));
                    snprintf(out_paths[cnt++], MAX_PATH_LEN, "%s", full);
                }
            }
            free(we);
        }
    }

    return cnt;
}

static int cmp_installed_games(const void *a, const void *b) {
    const InstalledGame *ga = (const InstalledGame *)a;
    const InstalledGame *gb = (const InstalledGame *)b;
    return strcasecmp(ga->title, gb->title);
}

int fs_scan_installed_games(const char *hdd_root, InstalledGame *games, int max_games) {
    if (!hdd_root || !games || max_games <= 0) return 0;
    int count = 0;

    FileEntry *entries = (FileEntry *)calloc(MAX_ENTRIES, sizeof(FileEntry));
    if (!entries) return 0;

    /* 1. Scan /dev_hdd0/PS3ISO */
    char dir_path[MAX_PATH_LEN];
    join_path(hdd_root, "PS3ISO", dir_path, sizeof(dir_path));
    int n = fs_list_dir(dir_path, entries, MAX_ENTRIES);
    for (int i = 0; i < n && count < max_games; i++) {
        if (entries[i].is_dir) continue;
        size_t nl = strlen(entries[i].name);
        if (nl < 5 || (strcasecmp(entries[i].name + nl - 4, ".iso") != 0 &&
                       strcasecmp(entries[i].name + nl - 4, ".bin") != 0)) continue;
        InstalledGame *g = &games[count++];
        memset(g, 0, sizeof(*g));
        size_t tlen = nl - 4; if (tlen >= sizeof(g->title)) tlen = sizeof(g->title) - 1;
        memcpy(g->title, entries[i].name, tlen); g->title[tlen] = '\0';
        extract_ps3_title_id(entries[i].name, g->title_id);
        strcpy(g->category, "ISO");
        join_path(dir_path, entries[i].name, g->main_path, sizeof(g->main_path));
        g->size = entries[i].size;
        g->size_known = 1;
        g->item_count = 1;
    }

    /* 2. Scan /dev_hdd0/GAMES (JB Folder games) */
    join_path(hdd_root, "GAMES", dir_path, sizeof(dir_path));
    n = fs_list_dir(dir_path, entries, MAX_ENTRIES);
    for (int i = 0; i < n && count < max_games; i++) {
        if (!entries[i].is_dir) continue;
        char full[MAX_PATH_LEN], sfo[MAX_PATH_LEN];
        join_path(dir_path, entries[i].name, full, sizeof(full));
        join_path(full, "PS3_GAME/PARAM.SFO", sfo, sizeof(sfo));
        InstalledGame *g = &games[count++];
        memset(g, 0, sizeof(*g));
        char cat[8] = "";
        if (fs_read_param_sfo(sfo, g->title, sizeof(g->title), g->title_id, sizeof(g->title_id), cat, sizeof(cat)) != 0 ||
            g->title[0] == '\0') {
            snprintf(g->title, sizeof(g->title), "%.120s", entries[i].name);
            extract_ps3_title_id(entries[i].name, g->title_id);
        }
        strcpy(g->category, "JB");
        snprintf(g->main_path, sizeof(g->main_path), "%s", full);
    }

    /* 3. Scan /dev_hdd0/game (OFW / PSN / CFW2OFW games - hanya yang playable HG/DG, lewati pure GD cache & NASIVA001) */
    join_path(hdd_root, "game", dir_path, sizeof(dir_path));
    n = fs_list_dir(dir_path, entries, MAX_ENTRIES);
    for (int i = 0; i < n && count < max_games; i++) {
        if (!entries[i].is_dir) continue;
        if (strcasecmp(entries[i].name, "NASIVA001") == 0) continue;
        char full[MAX_PATH_LEN], sfo[MAX_PATH_LEN];
        join_path(dir_path, entries[i].name, full, sizeof(full));
        join_path(full, "PARAM.SFO", sfo, sizeof(sfo));
        if (!fs_path_exists(sfo)) continue;

        char title[128] = "", tid[16] = "", cat[8] = "";
        if (fs_read_param_sfo(sfo, title, sizeof(title), tid, sizeof(tid), cat, sizeof(cat)) != 0) continue;
        /* Lewati folder gamedata/update murni (GD); mereka otomatis ikut terhapus bersama game utamanya */
        if (strcasecmp(cat, "GD") == 0) continue;
        if (title[0] == '\0') snprintf(title, sizeof(title), "%.120s", entries[i].name);
        if (tid[0] == '\0') snprintf(tid, sizeof(tid), "%.15s", entries[i].name);

        InstalledGame *g = &games[count++];
        memset(g, 0, sizeof(*g));
        snprintf(g->title, sizeof(g->title), "%s", title);
        snprintf(g->title_id, sizeof(g->title_id), "%s", tid);
        strcpy(g->category, "OFW");
        snprintf(g->main_path, sizeof(g->main_path), "%s", full);
    }

    /* Hitung jumlah folder gamedata/cache tambahan yang berkaitan untuk tiap game */
    for (int i = 0; i < count; i++) {
        int rel = 0;
        if (games[i].title_id[0] != '\0') {
            for (int j = 0; j < n; j++) {
                if (!entries[j].is_dir) continue;
                char full[MAX_PATH_LEN];
                join_path(dir_path, entries[j].name, full, sizeof(full));
                if (strcmp(full, games[i].main_path) == 0) continue;
                if (is_folder_related_to_tid(entries[j].name, games[i].title_id)) rel++;
            }
        }
        games[i].related_count = rel;
    }

    free(entries);
    if (count > 1) qsort(games, (size_t)count, sizeof(InstalledGame), cmp_installed_games);
    return count;
}

static int cmp_junk_desc(const void *a, const void *b) {
    const JunkItem *ja = (const JunkItem *)a;
    const JunkItem *jb = (const JunkItem *)b;
    if (jb->size > ja->size) return 1;
    if (jb->size < ja->size) return -1;
    return strcasecmp(ja->label, jb->label);
}

int fs_scan_junk_items(const char *hdd_root, JunkItem *items, int max_items) {
    if (!hdd_root || !items || max_items <= 0) return 0;
    int count = 0;

    FileEntry *entries = (FileEntry *)calloc(MAX_ENTRIES, sizeof(FileEntry));
    if (!entries) return 0;

    /* 1. Sisa file .PKG di /dev_hdd0/packages (sering memakan puluhan GB setelah instalasi) */
    char dir_path[MAX_PATH_LEN];
    join_path(hdd_root, "packages", dir_path, sizeof(dir_path));
    int n = fs_list_dir(dir_path, entries, MAX_ENTRIES);
    for (int i = 0; i < n && count < max_items; i++) {
        if (entries[i].is_dir) continue;
        size_t nl = strlen(entries[i].name);
        if (nl < 5 || strcasecmp(entries[i].name + nl - 4, ".pkg") != 0) continue;
        JunkItem *it = &items[count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->label, sizeof(it->label), "%.120s", entries[i].name);
        strcpy(it->tag, "PKG Sisa");
        join_path(dir_path, entries[i].name, it->path, sizeof(it->path));
        it->size       = entries[i].size;
        it->item_count = 1;
        it->selected   = 1;
    }

    /* 2. File sementara (.tmp / .part) di /dev_hdd0/tmp (aman, tidak menyentuh wmtmp/cover) */
    join_path(hdd_root, "tmp", dir_path, sizeof(dir_path));
    n = fs_list_dir(dir_path, entries, MAX_ENTRIES);
    for (int i = 0; i < n && count < max_items; i++) {
        if (entries[i].is_dir) continue;
        size_t nl = strlen(entries[i].name);
        int is_tmp = (nl >= 5 && (strcasecmp(entries[i].name + nl - 4, ".tmp") == 0 ||
                                  strcasecmp(entries[i].name + nl - 5, ".part") == 0));
        if (!is_tmp) continue;
        JunkItem *it = &items[count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->label, sizeof(it->label), "%.120s", entries[i].name);
        strcpy(it->tag, "Temp");
        join_path(dir_path, entries[i].name, it->path, sizeof(it->path));
        it->size       = entries[i].size;
        it->item_count = 1;
        it->selected   = 1;
    }

    /* 3. Gamedata/Patch Yatim (CATEGORY == "GD" di /dev_hdd0/game yang tidak punya game utamanya lagi) */
    InstalledGame *games = (InstalledGame *)calloc(MAX_INSTALLED_GAMES, sizeof(InstalledGame));
    if (games) {
        int gcnt = fs_scan_installed_games(hdd_root, games, MAX_INSTALLED_GAMES);
        join_path(hdd_root, "game", dir_path, sizeof(dir_path));
        n = fs_list_dir(dir_path, entries, MAX_ENTRIES);
        for (int i = 0; i < n && count < max_items; i++) {
            if (!entries[i].is_dir) continue;
            if (strcasecmp(entries[i].name, "NASIVA001") == 0) continue;
            char full[MAX_PATH_LEN], sfo[MAX_PATH_LEN];
            join_path(dir_path, entries[i].name, full, sizeof(full));
            join_path(full, "PARAM.SFO", sfo, sizeof(sfo));
            if (!fs_path_exists(sfo)) continue;

            char title[128] = "", tid[16] = "", cat[8] = "";
            if (fs_read_param_sfo(sfo, title, sizeof(title), tid, sizeof(tid), cat, sizeof(cat)) != 0) continue;
            /* STRICT: hanya kategori "GD" (Game Data/Patch), TIDAK PERNAH sentuh game HG/DG atau homebrew AP */
            if (strcasecmp(cat, "GD") != 0) continue;

            int matched = 0;
            for (int g = 0; g < gcnt; g++) {
                if (games[g].title_id[0] && is_folder_related_to_tid(entries[i].name, games[g].title_id)) {
                    matched = 1;
                    break;
                }
            }
            if (matched) continue;

            JunkItem *it = &items[count++];
            memset(it, 0, sizeof(*it));
            snprintf(it->label, sizeof(it->label), "%.86s [%.32s]",
                     title[0] ? title : entries[i].name, entries[i].name);
            strcpy(it->tag, "Gamedata Yatim");
            snprintf(it->path, sizeof(it->path), "%s", full);
            int ic = 0;
            it->size       = fs_calc_dir_size_and_count(full, &ic);
            it->item_count = (ic > 0) ? ic : 1;
            it->selected   = 1;
        }
        free(games);
    }

    free(entries);
    if (count > 1) qsort(items, (size_t)count, sizeof(JunkItem), cmp_junk_desc);
    return count;
}

/* =========================================================================
 * CEK RUANG DISK (HDD0 / USB FAT32 / USB NTFS) & PARSER TAG UKURAN FOLDER
 * ========================================================================= */
int fs_get_disk_space(const char *path, uint64_t *total_out, uint64_t *free_out) {
    if (total_out) *total_out = 0;
    if (free_out)  *free_out  = 0;
    if (!path || !path[0]) return -1;

    if (ntfsro_is_path(path)) {
        return ntfsro_get_space(path, total_out, free_out);
    }

#ifdef USE_EXFAT
    if (fs_is_exfat_path(path)) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(path, fpath, sizeof(fpath)) != 0) return -1;
        char drv[8];
        snprintf(drv, sizeof(drv), "%.2s", fpath);
        DWORD fre_clust = 0;
        FATFS *pfs = NULL;
        if (f_getfree(drv, &fre_clust, &pfs) != FR_OK || !pfs) return -1;
        uint64_t sec_sz = 512ULL;
        uint64_t cl_sz  = (uint64_t)pfs->csize * sec_sz;
        if (total_out) *total_out = (pfs->n_fatent >= 2) ? ((uint64_t)(pfs->n_fatent - 2) * cl_sz) : 0ULL;
        if (free_out)  *free_out  = (uint64_t)fre_clust * cl_sz;
        return 0;
    }
#endif

#ifdef USE_NTFS
    if (is_ntfs_path(path)) {
        char root[64];
        const char *p = (path[0] == '/') ? (path + 1) : path;
        const char *col = strchr(p, ':');
        if (col && (size_t)(col - p) < sizeof(root) - 3) {
            size_t n = (size_t)(col - p);
            memcpy(root, p, n);
            root[n] = ':'; root[n + 1] = '/'; root[n + 2] = '\0';
        } else {
            snprintf(root, sizeof(root), "%.60s", p);
        }
        struct statvfs vfs;
        memset(&vfs, 0, sizeof(vfs));
        if (ps3ntfs_statvfs(root, &vfs) != 0) return -1;
        uint64_t bsz = vfs.f_frsize ? (uint64_t)vfs.f_frsize : (uint64_t)vfs.f_bsize;
        if (total_out) *total_out = bsz * (uint64_t)vfs.f_blocks;
        if (free_out)  *free_out  = bsz * (uint64_t)vfs.f_bfree;
        return 0;
    }
#endif

#ifdef __lv2ppu__
    /* Ambil root device: /dev_hdd0/ atau /dev_usb000/ */
    char dev[32] = "/dev_hdd0/";
    if (path[0] == '/') {
        const char *sl = strchr(path + 1, '/');
        size_t n = sl ? (size_t)(sl - path) : strlen(path);
        if (n > 1 && n < sizeof(dev) - 2) {
            memcpy(dev, path, n);
            dev[n] = '/'; dev[n + 1] = '\0';
        }
    }
    u32 bsize = 0;
    u64 fblocks = 0;
    if (sysFsGetFreeSize(dev, &bsize, &fblocks) != 0) return -1;
    uint64_t fb = (uint64_t)bsize * (uint64_t)fblocks;
    if (free_out) *free_out = fb;
    return (bsize > 0) ? 0 : -1;
#else
    return 0;
#endif
}

/* Baca estimasi ukuran dari nama folder master, misal "[3,53 GB]", "[6.18 GB]", "[1GB]", "[850 MB]" */
uint64_t parse_size_from_name(const char *name) {
    if (!name) return 0;
    const char *p = name;
    while (*p) {
        if (*p == '[' || *p == '(') {
            const char *q = p + 1;
            while (*q == ' ') q++;
            if (isdigit((unsigned char)*q)) {
                double val = 0.0, frac = 0.0, div = 1.0;
                int in_frac = 0;
                while (*q && (isdigit((unsigned char)*q) || *q == '.' || *q == ',')) {
                    if (*q == '.' || *q == ',') { in_frac = 1; }
                    else if (!in_frac) { val = val * 10.0 + (*q - '0'); }
                    else { div *= 10.0; frac += (*q - '0') / div; }
                    q++;
                }
                while (*q == ' ') q++;
                double total = val + frac;
                if (total > 0.0) {
                    if ((q[0] == 'G' || q[0] == 'g') && (q[1] == 'B' || q[1] == 'b' || q[1] == ']' || q[1] == ')' || q[1] == ' ')) {
                        return (uint64_t)(total * 1024.0 * 1024.0 * 1024.0);
                    }
                    if ((q[0] == 'M' || q[0] == 'm') && (q[1] == 'B' || q[1] == 'b' || q[1] == ']' || q[1] == ')' || q[1] == ' ')) {
                        return (uint64_t)(total * 1024.0 * 1024.0);
                    }
                }
            }
        }
        p++;
    }
    return 0;
}

void fs_get_ps3_sysinfo(Ps3SysInfo *info) {
    if (!info) return;
    memset(info, 0, sizeof(*info));
#ifdef __lv2ppu__
    /* Suhu CPU (0) & RSX (1) via syscall 383 (sys_game_get_temperature) */
    u32 t_cpu = 0, t_rsx = 0;
    { lv2syscall2(383, 0, (u64)&t_cpu); }
    { lv2syscall2(383, 1, (u64)&t_rsx); }
    info->cpu_c = (t_cpu > 150) ? (int)(t_cpu >> 24) : (int)t_cpu;
    info->rsx_c = (t_rsx > 150) ? (int)(t_rsx >> 24) : (int)t_rsx;

    /* Kecepatan kipas (%) via syscall 409 (sys_sm_get_fan_policy) */
    u8 st = 0, mode = 0, spd = 0, unk = 0;
    { lv2syscall5(409, 0, (u64)&st, (u64)&mode, (u64)&spd, (u64)&unk); }
    if (spd > 0) info->fan_pct = ((int)spd * 100 + 127) / 255;

    /* Deteksi PS3HEN via syscall 8 opcode 0x1337 */
    {
        lv2syscall1(8, 0x1337);
        s32 r = (s32)p1;
        if (r == 0x1337) info->is_hen = 1;
    }

    /* Memori bebas via syscall 352 (sys_memory_get_user_memory_size) */
    struct { u32 total; u32 avail; } minfo = { 0, 0 };
    { lv2syscall1(352, (u64)&minfo); }
    info->free_ram_bytes = (uint64_t)minfo.avail;

    /* Total waktu nyala PS3 & jumlah mati paksa via SYSCON syscall 391 (0x187, sys_sm_request_be_count).
     * Dibaca sekali lalu di-cache agar tidak membebani SYSCON setiap detik. */
    static int      s_be_init = 0;
    static int      s_be_ok   = 0;
    static uint32_t s_be_runtime = 0;
    static uint32_t s_be_on      = 0;
    static uint32_t s_be_off     = 0;
    if (!s_be_init) {
        s_be_init = 1;
        s32 arg_1 = 0, total_time_sec = 0, power_on_ctr = 0, power_off_ctr = 0;
        lv2syscall4(391, (u64)&arg_1, (u64)&total_time_sec, (u64)&power_on_ctr, (u64)&power_off_ctr);
        s32 ret = (s32)p1;
        if (ret == 0 && ((uint32_t)total_time_sec > 0 || power_on_ctr > 0 || power_off_ctr > 0)) {
            s_be_ok      = 1;
            s_be_runtime = (uint32_t)total_time_sec;
            s_be_on      = (power_on_ctr > 0) ? (uint32_t)power_on_ctr : 0;
            s_be_off     = (power_off_ctr > 0) ? (uint32_t)power_off_ctr : 0;
        }
    }
    if (s_be_ok) {
        info->syscon_ok          = 1;
        info->total_runtime_sec  = s_be_runtime;
        info->bringup_count      = s_be_on;
        info->shutdown_count     = s_be_off;
        info->improper_shutdowns = (s_be_on > s_be_off) ? (s_be_on - s_be_off) : 0;
    }

    /* Deteksi Tipe/Model PS3 via IDPS (byte[7] Product Sub-Code).
     * Prioritaskan AIM syscall 867 (0x19003, ss_aim_get_device_id) yang bekerja di PS3HEN & CFW,
     * lalu fallback ke syscall 870 (sys_ss_get_console_id) untuk CFW lama. */
    static int  s_mdl_init = 0;
    static char s_mdl_str[24] = "PS3";
    if (!s_mdl_init) {
        s_mdl_init = 1;
        uint8_t idps[16];
        int got_idps = 0;
        memset(idps, 0, sizeof(idps));
        {
            lv2syscall2(867, 0x19003, (u64)idps);
            if ((s32)p1 == 0 && idps[7] != 0) got_idps = 1;
        }
        if (!got_idps) {
            memset(idps, 0, sizeof(idps));
            lv2syscall1(870, (u64)idps);
            if ((s32)p1 == 0 && idps[7] != 0) got_idps = 1;
        }
        if (got_idps) {
            const char *m = NULL;
            switch (idps[7]) {
                case 0x01: m = "CECHA Fat";        break;
                case 0x02: m = "CECHB Fat";        break;
                case 0x03: m = "CECHC Fat";        break;
                case 0x04: m = "CECHE Fat";        break;
                case 0x05: m = "CECHG Fat";        break;
                case 0x06: m = "CECHH Fat";        break;
                case 0x07: m = "CECHJ/K Fat";      break;
                case 0x08: m = "CECHL-Q Fat";      break;
                case 0x09: m = "CECH-20xx Slim";   break;
                case 0x0A: m = "CECH-21xx Slim";   break;
                case 0x0B: m = "CECH-25xx Slim";   break;
                case 0x0C: m = "CECH-30xx Slim";   break;
                case 0x0D:
                case 0x0E:
                case 0x0F:
                case 0x10: m = "CECH-40xx S.Slim"; break;
                case 0x11:
                case 0x12:
                case 0x13: m = "CECH-42xx S.Slim"; break;
                case 0x14: m = "CECH-43xx S.Slim"; break;
                default:   m = NULL;               break;
            }
            if (m) snprintf(s_mdl_str, sizeof(s_mdl_str), "%s", m);
            else   snprintf(s_mdl_str, sizeof(s_mdl_str), "PS3 (%02X)", (unsigned)idps[7]);
        }
    }
    snprintf(info->ps3_model, sizeof(info->ps3_model), "%s", s_mdl_str);
#else
    snprintf(info->ps3_model, sizeof(info->ps3_model), "PS3");
#endif
}
