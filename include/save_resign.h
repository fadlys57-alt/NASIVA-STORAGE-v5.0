#ifndef PS3FM_SAVE_RESIGN_H
#define PS3FM_SAVE_RESIGN_H

#include <stdint.h>
#include <stddef.h>
#include "fs_ops.h"

#define MAX_SAVEDATA_LIST 512

typedef struct {
    char title[128];
    char subtitle[128];
    char title_id[16];
    char dir_name[128];
    char full_path[MAX_PATH_LEN];
    int  selected;
} SavedataEntry;

/* Inisialisasi engine resign (baca IDPS, PSID, User ID, Account ID PS3 + load games.conf) */
int  save_resign_init(void);

/* Dapatkan folder savedata user aktif di PS3 (misal "/dev_hdd0/home/00000001/savedata") */
const char *save_resign_get_user_dir(void);

/* Dapatkan info singkat profil PS3 yang terdeteksi (untuk tampil di status bar) */
void save_resign_get_info(char *out, size_t out_len);

/* Resign 1 folder savedata PS3 (patch PARAM.SFO + unlock copy-lock + resign PARAM.PFD)
 * Mengembalikan 0 jika sukses, negatif jika gagal. */
int  save_resign_folder(const char *save_dir, char *err_out, size_t err_len);

/* Scan semua savedata di folder savedata user aktif */
int  fs_scan_savedata(const char *save_root, SavedataEntry *out, int max_out);

#endif /* PS3FM_SAVE_RESIGN_H */
