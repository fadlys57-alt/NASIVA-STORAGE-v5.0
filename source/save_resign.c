#include "save_resign.h"
#include "apollo.h"
#include "pfd.h"
#include "sfo.h"
#include "backend.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef __lv2ppu__
#include <ppu-lv2.h>
#define SYS_SS_APPLIANCE_INFO_MANAGER 867
#define AIM_GET_DEVICE_ID             0x19003
#define AIM_GET_OPEN_PSID             0x19005
static int ps3_get_idps(uint8_t *idps) {
    lv2syscall2(SYS_SS_APPLIANCE_INFO_MANAGER, (uint64_t)AIM_GET_DEVICE_ID, (uint64_t)idps);
    return_to_user_prog(int);
}
static int ps3_get_psid(uint8_t *psid) {
    lv2syscall2(SYS_SS_APPLIANCE_INFO_MANAGER, (uint64_t)AIM_GET_OPEN_PSID, (uint64_t)psid);
    return_to_user_prog(int);
}
#endif

/* =========================================================================
 * APOLLO COMPAT HELPERS (list_t, wildcard_match, hex, read/write_buffer)
 * ========================================================================= */
list_t *list_alloc(void) {
    return (list_t *)calloc(1, sizeof(list_t));
}

void list_free(list_t *list) {
    if (!list) return;
    list_node_t *n = list->head;
    while (n) {
        list_node_t *nx = n->next;
        free(n);
        n = nx;
    }
    free(list);
}

list_node_t *list_append(list_t *list, void *value) {
    if (!list) return NULL;
    list_node_t *n = (list_node_t *)calloc(1, sizeof(list_node_t));
    if (!n) return NULL;
    n->value = value;
    if (!list->head) { list->head = list->tail = n; }
    else { list->tail->next = n; list->tail = n; }
    list->count++;
    return n;
}

list_node_t *list_head(list_t *list) { return list ? list->head : NULL; }
list_node_t *list_tail(list_t *list) { return list ? list->tail : NULL; }
list_node_t *list_next(list_node_t *node) { return node ? node->next : NULL; }
void        *list_get(list_node_t *node)  { return node ? node->value : NULL; }
uint32_t     list_count(list_t *list)     { return list ? list->count : 0; }

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

uint8_t *x_to_u8_buffer(const char *hex) {
    if (!hex) return NULL;
    size_t len = strlen(hex);
    if (len == 0 || (len & 1)) return NULL;
    uint8_t *out = (uint8_t *)malloc(len / 2);
    if (!out) return NULL;
    for (size_t i = 0; i < len / 2; i++) {
        int hi = hex_val(hex[i * 2]);
        int lo = hex_val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) { free(out); return NULL; }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return out;
}

int wildcard_match(const char *data, const char *mask) {
    if (!data || !mask) return 0;
    if (*mask == '\0') return (*data == '\0');
    if (*mask == '*') {
        return wildcard_match(data, mask + 1) || (*data != '\0' && wildcard_match(data + 1, mask));
    }
    if (*mask == '?' || *mask == *data) {
        return (*data != '\0') && wildcard_match(data + 1, mask + 1);
    }
    return 0;
}

int wildcard_match_icase(const char *data, const char *mask) {
    if (!data || !mask) return 0;
    if (*mask == '\0') return (*data == '\0');
    if (*mask == '*') {
        return wildcard_match_icase(data, mask + 1) || (*data != '\0' && wildcard_match_icase(data + 1, mask));
    }
    if (*mask == '?' || tolower((unsigned char)*mask) == tolower((unsigned char)*data)) {
        return (*data != '\0') && wildcard_match_icase(data + 1, mask + 1);
    }
    return 0;
}

int read_buffer(const char *file_path, uint8_t **buf, size_t *size) {
    FILE *fp = fopen(file_path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsize < 0) { fclose(fp); return -1; }
    uint8_t *data = (uint8_t *)malloc((size_t)fsize + 1);
    if (!data) { fclose(fp); return -1; }
    size_t nr = fread(data, 1, (size_t)fsize, fp);
    fclose(fp);
    data[nr] = 0;
    *buf = data;
    if (size) *size = nr;
    return 0;
}

int write_buffer(const char *file_path, uint8_t *buf, size_t size) {
    FILE *fp = fopen(file_path, "wb");
    if (!fp) return -1;
    size_t nw = fwrite(buf, 1, size, fp);
    fclose(fp);
    return (nw == size) ? 0 : -1;
}

/* =========================================================================
 * PS3 HEN CONSOLE PROFILE (IDPS, PSID, User ID, Account ID dari xRegistry)
 * ========================================================================= */
static int      g_resign_ready = 0;
static uint8_t  g_idps[16];
static uint8_t  g_psid[16];
static uint32_t g_user_id = 1;
static uint64_t g_account_id = 0;
static char     g_user_savedir[128] = "/dev_hdd0/home/00000001/savedata";

static long search_mem(const uint8_t *hay, size_t hay_len, const char *needle, size_t nlen) {
    if (!hay || !needle || nlen == 0 || hay_len < nlen) return -1;
    for (size_t i = 0; i + nlen <= hay_len; i++) {
        if (memcmp(hay + i, needle, nlen) == 0) return (long)i;
    }
    return -1;
}

static uint64_t read_xreg_account_id(uint32_t uid) {
    uint8_t *buf = NULL;
    size_t blen = 0;
    if (read_buffer("/dev_flash2/etc/xRegistry.sys", &buf, &blen) != 0 || blen < 0x15000) {
        free(buf);
        return 0;
    }
    char key[96];
    snprintf(key, sizeof(key), "/setting/user/%08u/npaccount/accountid", (unsigned)uid);
    long pos = search_mem(buf, 0x10000, key, strlen(key));
    uint64_t aid = 0;
    if (pos >= 0x15) {
        uint16_t off = (uint16_t)(pos - 0x15);
        uint8_t hi = (uint8_t)(off >> 8), lo = (uint8_t)(off & 0xFF);
        for (size_t i = 0x10000; i + 24 < blen && i < 0x15000; i++) {
            if (buf[i] == hi && buf[i + 1] == lo && buf[i + 4] == 0x00 && buf[i + 5] == 0x11 && buf[i + 6] == 0x02) {
                char hex[17];
                memcpy(hex, buf + i + 7, 16);
                hex[16] = '\0';
                unsigned long long v = 0;
                if (sscanf(hex, "%llx", &v) == 1) aid = (uint64_t)v;
                break;
            }
        }
    }
    free(buf);
    return aid;
}

static uint32_t detect_active_user_id(void) {
    /* Cari folder user pertama yang ada di /dev_hdd0/home/00000001..00000099 */
    for (uint32_t u = 1; u <= 99; u++) {
        char p[64];
        snprintf(p, sizeof(p), "/dev_hdd0/home/%08u", (unsigned)u);
        if (fs_path_exists(p)) return u;
    }
    return 1;
}

int save_resign_init(void) {
    if (g_resign_ready) return 0;
    memset(g_idps, 0, sizeof(g_idps));
    memset(g_psid, 0, sizeof(g_psid));

#ifdef __lv2ppu__
    ps3_get_idps(g_idps);
    ps3_get_psid(g_psid);
#endif

    g_user_id    = detect_active_user_id();
    g_account_id = read_xreg_account_id(g_user_id);
    snprintf(g_user_savedir, sizeof(g_user_savedir), "/dev_hdd0/home/%08u/savedata", (unsigned)g_user_id);
    fs_mkdir_p(g_user_savedir);

    /* Muat kunci PFD & database games.conf (/dev_hdd0/game/NASIVA001/USRDIR/games.conf) */
    pfd_util_setup_keys();
    g_resign_ready = 1;
    return 0;
}

const char *save_resign_get_user_dir(void) {
    if (!g_resign_ready) save_resign_init();
    return g_user_savedir;
}

void save_resign_get_info(char *out, size_t out_len) {
    if (!g_resign_ready) save_resign_init();
    snprintf(out, out_len, "User: %08u  |  AccID: %016llX",
             (unsigned)g_user_id, (unsigned long long)g_account_id);
}

int save_resign_folder(const char *save_dir, char *err_out, size_t err_len) {
    if (err_out && err_len > 0) err_out[0] = '\0';
    if (!g_resign_ready) save_resign_init();
    if (!save_dir || !save_dir[0]) return -1;

    char dir_slash[MAX_PATH_LEN];
    size_t dlen = strlen(save_dir);
    snprintf(dir_slash, sizeof(dir_slash), (dlen > 0 && save_dir[dlen - 1] == '/') ? "%s" : "%s/", save_dir);

    char sfo_path[MAX_PATH_LEN], pfd_path[MAX_PATH_LEN];
    snprintf(sfo_path, sizeof(sfo_path), "%sPARAM.SFO", dir_slash);
    snprintf(pfd_path, sizeof(pfd_path), "%sPARAM.PFD", dir_slash);

    if (!fs_path_exists(sfo_path)) {
        if (err_out) snprintf(err_out, err_len, "PARAM.SFO tidak ditemukan");
        return -2;
    }

    char title[128] = "", tid[16] = "", cat[8] = "";
    fs_read_param_sfo(sfo_path, title, sizeof(title), tid, sizeof(tid), cat, sizeof(cat));
    if (strlen(tid) < 9) {
        extract_ps3_title_id(save_dir, tid);
    }
    char game_id[10] = {0};
    if (strlen(tid) >= 9) { memcpy(game_id, tid, 9); game_id[9] = '\0'; }
    else                  { snprintf(game_id, sizeof(game_id), "BLES00000"); }

    /* 1. Patch PARAM.SFO: ganti User ID, PSID, Account ID & hapus Copy Protection */
    char acct_str[SFO_ACCOUNT_ID_SIZE + 1];
    memset(acct_str, 0, sizeof(acct_str));
    if (g_account_id != 0) {
        snprintf(acct_str, sizeof(acct_str), "%016llx", (unsigned long long)g_account_id);
    }

    sfo_patch_t patch;
    memset(&patch, 0, sizeof(patch));
    patch.flags      = SFO_PATCH_FLAG_REMOVE_COPY_PROTECTION;
    patch.user_id    = g_user_id;
    patch.psid       = g_psid;
    patch.account_id = acct_str;
    patch.directory  = NULL;

    if (patch_sfo(sfo_path, &patch) < 0) {
        if (err_out) snprintf(err_out, err_len, "Gagal patch PARAM.SFO");
        return -3;
    }

    /* 2. Resign PARAM.PFD dengan IDPS + UserID + kunci games.conf */
    if (fs_path_exists(pfd_path)) {
        if (!pfd_util_init(g_idps, g_user_id, game_id, dir_slash)) {
            pfd_util_end();
            if (err_out) snprintf(err_out, err_len, "Gagal inisialisasi PARAM.PFD (%s)", game_id);
            return -4;
        }
        int prc = pfd_util_process(PFD_CMD_UPDATE, 0);
        pfd_util_end();
        if (prc != SUCCESS) {
            if (err_out) snprintf(err_out, err_len, "Gagal resign PARAM.PFD (%s)", game_id);
            return -5;
        }
    }

    return 0;
}

static int cmp_savedata(const void *a, const void *b) {
    const SavedataEntry *sa = (const SavedataEntry *)a;
    const SavedataEntry *sb = (const SavedataEntry *)b;
    return strcasecmp(sa->title, sb->title);
}

int fs_scan_savedata(const char *save_root, SavedataEntry *out, int max_out) {
    if (!save_root || !out || max_out <= 0) return 0;
    FileEntry *entries = (FileEntry *)calloc(MAX_ENTRIES, sizeof(FileEntry));
    if (!entries) return 0;

    int n = fs_list_dir(save_root, entries, MAX_ENTRIES);
    int cnt = 0;
    size_t rl = strlen(save_root);
    const char *sep = (rl > 0 && save_root[rl - 1] == '/') ? "" : "/";

    for (int i = 0; i < n && cnt < max_out; i++) {
        if (!entries[i].is_dir) continue;
        char full[MAX_PATH_LEN], sfo[MAX_PATH_LEN];
        snprintf(full, sizeof(full), "%s%s%s", save_root, sep, entries[i].name);
        snprintf(sfo, sizeof(sfo), "%s/PARAM.SFO", full);
        if (!fs_path_exists(sfo)) continue;

        SavedataEntry *sd = &out[cnt++];
        memset(sd, 0, sizeof(*sd));
        char cat[8] = "";
        fs_read_param_sfo(sfo, sd->title, sizeof(sd->title), sd->title_id, sizeof(sd->title_id), cat, sizeof(cat));
        if (sd->title[0] == '\0') snprintf(sd->title, sizeof(sd->title), "%.120s", entries[i].name);
        if (sd->title_id[0] == '\0') extract_ps3_title_id(entries[i].name, sd->title_id);
        snprintf(sd->dir_name, sizeof(sd->dir_name), "%.120s", entries[i].name);
        snprintf(sd->full_path, sizeof(sd->full_path), "%s", full);
    }

    free(entries);
    if (cnt > 1) qsort(out, (size_t)cnt, sizeof(SavedataEntry), cmp_savedata);
    return cnt;
}
