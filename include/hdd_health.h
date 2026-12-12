#ifndef PS3FM_HDD_HEALTH_H
#define PS3FM_HDD_HEALTH_H

#include <stdint.h>
#include <stddef.h>
#include "fs_ops.h"

#define HDD_STATUS_UNKNOWN 0
#define HDD_STATUS_OK      1
#define HDD_STATUS_WARN    2
#define HDD_STATUS_FAIL    3

typedef struct {
    int      identify_ok;
    int      smart_ok;
    int      frozen_skipped;
    int      is_ssd;

    char     model[48];
    char     serial_masked[24];
    char     firmware[16];
    uint64_t capacity_bytes;

    int      temp_c;                /* -1 jika tidak terbaca */
    uint64_t power_on_hours;        /* UINT64_MAX jika tidak terbaca */
    uint64_t power_cycles;
    int      ssd_life_pct;          /* -1 jika bukan SSD / tidak dilaporkan */

    uint64_t reallocated_sectors;   /* SMART ID 5   */
    uint64_t spin_retry_count;      /* SMART ID 10  */
    uint64_t uncorrectable_errors;  /* SMART ID 187 */
    uint64_t reallocation_events;   /* SMART ID 196 */
    uint64_t pending_sectors;       /* SMART ID 197 */
    uint64_t offline_uncorrectable; /* SMART ID 198 */
    uint64_t crc_errors;            /* SMART ID 199 */

    int      thresh_breached;       /* 1 jika ada atribut value <= thresh (saat ini) */
    int      worst_breached;        /* 1 jika pernah melewati thresh (worst <= thresh) */

    int      health_pct;            /* 0..100, atau -1 jika SMART tidak tersedia */
    int      status;                /* HDD_STATUS_* */
    char     status_label[32];
    char     note[160];
    char     diag_code[64];

    /* Hasil Tes Kecepatan HDD Internal (opsional, dipicu tombol Kotak) */
    int      has_speed;
    double   write_mbps;
    double   read_mbps;
    char     speed_verdict[128];
} HddHealthInfo;

#define USB_SPEED_SLOW    0
#define USB_SPEED_NORMAL  1
#define USB_SPEED_OPTIMAL 2

typedef struct {
    int      ok;
    char     device_label[48];
    char     device_tag[16];
    char     device_path[MAX_PATH_LEN];
    char     test_file[256];
    int      used_temp_write;       /* 0 = read-only file game yang ada; 1 = temp write+read */
    uint64_t tested_bytes;
    double   read_mbps;
    double   write_mbps;
    int      rating;                /* USB_SPEED_* */
    char     verdict_title[64];
    char     verdict_desc[160];
} UsbSpeedResult;

typedef void (*BenchStepCallback)(const char *subtitle, const char *detail, int pct);

/* Baca IDENTIFY + SMART HDD/SSD internal PS3 (read-only + proteksi freeze journal) */
void hdd_health_read(HddHealthInfo *out);
void hdd_health_clear_journal(void);

/* Parser pure-C (juga dipakai unit test host) */
int  hdd_health_parse_buffers(const uint8_t identify_512[512],
                              const uint8_t smart_512[512],
                              const uint8_t thresh_512[512],
                              HddHealthInfo *out);

/* Tes kecepatan Write + Read 32 MB pada /dev_hdd0 (aman, file temp langsung dihapus) */
int  hdd_health_run_speed_test(HddHealthInfo *info, BenchStepCallback on_step);

/* Tes kecepatan USB (mendukung NTFS, EXT, dan FAT32; prioritaskan read-only file besar) */
int  usb_speed_test_run(const char *dev_label, const char *dev_tag, const char *dev_path,
                        UsbSpeedResult *out, BenchStepCallback on_step);

/* Klasifikasi kecepatan USB PS3 (pure-C, host-testable) */
/* Tes cepat 4 MB read-only untuk status header (Sempurna / Cukup / Lambat) */
int  usb_quick_speed_probe(const char *dev_path, double *mbps_out, int *rating_out);

void usb_speed_classify(double read_mbps, int *rating_out,
                        char *title_out, size_t title_len,
                        char *desc_out, size_t desc_len);

#endif /* PS3FM_HDD_HEALTH_H */
