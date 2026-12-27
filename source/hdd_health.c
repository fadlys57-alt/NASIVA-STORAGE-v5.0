#include "ps3_ntfs_ro.h"
#include "hdd_health.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <malloc.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef __lv2ppu__
#include <ppu-lv2.h>
#include <sys/file.h>
#endif

#ifdef USE_NTFS
#include "ntfs.h"
#endif
#ifdef USE_EXFAT
#include "fatfs/ff.h"
#endif

#define SMART_JOURNAL_PATH "/dev_hdd0/tmp/nasiva_smart_journal.txt"
#define HDD_BENCH_PATH     "/dev_hdd0/tmp/nasiva_hdd_bench.tmp"
#define HDD_BENCH_MB       32
#define USB_READ_BENCH_MB  32
#define USB_TEMP_BENCH_MB  16
#define BENCH_CHUNK_SIZE   (1024 * 1024) /* 1 MB aligned */

static double bench_time_sec(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + ((double)tv.tv_usec / 1e6);
}

/* =========================================================================
 * PURE-C ATA IDENTIFY & SMART PARSER (Big-Endian / Little-Endian Safe)
 * ========================================================================= */
static unsigned ata_word(const uint8_t *b, int i, int swapped) {
    return swapped
        ? (unsigned)((b[2 * i] << 8) | b[2 * i + 1])
        : (unsigned)(b[2 * i] | (b[2 * i + 1] << 8));
}

static void trim_ascii(char *dst, size_t dst_len, const char *src, int n) {
    int a = 0, z = n;
    while (a < z && (src[a] == ' ' || src[a] == '\0')) a++;
    while (z > a && (src[z - 1] == ' ' || src[z - 1] == '\0')) z--;
    size_t j = 0;
    for (int i = a; i < z && j + 1 < dst_len; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[j++] = (c >= 0x20 && c < 0x7f) ? (char)c : ' ';
    }
    dst[j] = '\0';
}

static void ata_read_string(const uint8_t *b, int first_word, int nwords, int swapped, char *out, size_t out_len) {
    char raw[64];
    if (nwords > 32) nwords = 32;
    for (int k = 0; k < nwords; k++) {
        unsigned w = ata_word(b, first_word + k, swapped);
        raw[2 * k]     = (char)((w >> 8) & 0xff);
        raw[2 * k + 1] = (char)(w & 0xff);
    }
    trim_ascii(out, out_len, raw, 2 * nwords);
}

static void mask_serial_str(const char *serial, char *out, size_t out_len) {
    size_t len = strlen(serial);
    size_t j = 0;
    for (size_t i = 0; i < len && j + 1 < out_len; i++) {
        out[j++] = (len > 6 && (i < 2 || i >= len - 2)) ? serial[i] : '*';
    }
    out[j] = '\0';
}

static int ata_detect_swapped(const uint8_t *id_buf) {
    if (id_buf[510] == 0xA5) return 0;
    if (id_buf[511] == 0xA5) return 1;
    return 0;
}

static void ata_unswap_bytes(uint8_t *buf, int n) {
    for (int i = 0; i + 1 < n; i += 2) {
        uint8_t t = buf[i];
        buf[i] = buf[i + 1];
        buf[i + 1] = t;
    }
}

static int valid_id_word(unsigned w) {
    return ((w & 0xC000U) == 0x4000U);
}

int hdd_health_parse_buffers(const uint8_t identify_512[512],
                             const uint8_t smart_512[512],
                             const uint8_t thresh_512[512],
                             HddHealthInfo *out) {
    if (!out) return -1;
    out->temp_c = -1;
    out->power_on_hours = UINT64_MAX;
    out->ssd_life_pct = -1;
    out->health_pct = -1;
    out->status = HDD_STATUS_UNKNOWN;

    int swapped = 0;
    if (identify_512) {
        int nz = 0;
        for (int i = 0; i < 512; i++) nz |= identify_512[i];
        if (nz) {
            swapped = ata_detect_swapped(identify_512);
            char serial_raw[32] = "";
            ata_read_string(identify_512, 10, 10, swapped, serial_raw, sizeof(serial_raw));
            mask_serial_str(serial_raw, out->serial_masked, sizeof(out->serial_masked));
            ata_read_string(identify_512, 23, 4, swapped, out->firmware, sizeof(out->firmware));
            ata_read_string(identify_512, 27, 20, swapped, out->model, sizeof(out->model));

            unsigned w83 = ata_word(identify_512, 83, swapped);
            int lba48 = valid_id_word(w83) && ((w83 & (1U << 10)) != 0);
            uint64_t sectors = 0;
            if (lba48) {
                sectors = (uint64_t)ata_word(identify_512, 100, swapped)
                        | ((uint64_t)ata_word(identify_512, 101, swapped) << 16)
                        | ((uint64_t)ata_word(identify_512, 102, swapped) << 32)
                        | ((uint64_t)ata_word(identify_512, 103, swapped) << 48);
            } else {
                sectors = (uint64_t)ata_word(identify_512, 60, swapped)
                        | ((uint64_t)ata_word(identify_512, 61, swapped) << 16);
            }
            uint64_t lsize = 512;
            unsigned w106 = ata_word(identify_512, 106, swapped);
            if (valid_id_word(w106) && (w106 & (1U << 12))) {
                uint64_t lw = (uint64_t)ata_word(identify_512, 117, swapped)
                            | ((uint64_t)ata_word(identify_512, 118, swapped) << 16);
                if (lw >= 256) lsize = lw * 2ULL;
            }
            if (sectors > 0 && out->capacity_bytes == 0) {
                out->capacity_bytes = sectors * lsize;
            }
            unsigned rot = ata_word(identify_512, 217, swapped);
            out->is_ssd = (rot == 1) ? 1 : 0;
            if (out->model[0] != '\0') out->identify_ok = 1;
        }
    }

    if (!smart_512) return out->identify_ok ? 0 : -1;

    uint8_t sbuf[512], tbuf[512];
    memcpy(sbuf, smart_512, 512);
    if (swapped) ata_unswap_bytes(sbuf, 512);
    if (thresh_512) {
        memcpy(tbuf, thresh_512, 512);
        if (swapped) ata_unswap_bytes(tbuf, 512);
    }

    int attr_count = 0;
    for (int i = 0; i < 30; i++) {
        const uint8_t *e = sbuf + 2 + i * 12;
        uint8_t id = e[0];
        if (id == 0) continue;
        attr_count++;

        uint8_t val   = e[3];
        uint8_t worst = e[4];
        uint64_t raw  = 0;
        for (int k = 5; k >= 0; k--) raw = (raw << 8) | e[5 + k];

        uint8_t thresh = 0;
        if (thresh_512) {
            for (int j = 0; j < 30; j++) {
                if (tbuf[2 + j * 12] == id) {
                    thresh = tbuf[2 + j * 12 + 1];
                    break;
                }
            }
        }

        if (thresh > 0) {
            if (val <= thresh)   out->thresh_breached = 1;
            if (worst <= thresh) out->worst_breached  = 1;
        }

        switch (id) {
            case 5:   out->reallocated_sectors   = raw & 0xFFFFFFFFULL; break;
            case 9:   out->power_on_hours        = raw & 0xFFFFFFULL;   break;
            case 10:  out->spin_retry_count      = raw & 0xFFFFFFFFULL; break;
            case 12:  out->power_cycles          = raw & 0xFFFFFFFFULL; break;
            case 187: out->uncorrectable_errors  = raw & 0xFFFFFFFFULL; break;
            case 190:
                if (out->temp_c < 0) out->temp_c = (int)(raw & 0xFF);
                break;
            case 194:
                out->temp_c = (int)(raw & 0xFF);
                break;
            case 196: out->reallocation_events   = raw & 0xFFFFFFFFULL; break;
            case 197: out->pending_sectors       = raw & 0xFFFFFFFFULL; break;
            case 198: out->offline_uncorrectable = raw & 0xFFFFFFFFULL; break;
            case 199: out->crc_errors            = raw & 0xFFFFFFFFULL; break;
            case 177:
            case 202:
            case 231:
            case 233:
                if (out->is_ssd && val >= 1 && val <= 100 && out->ssd_life_pct < 0) {
                    out->ssd_life_pct = (int)val;
                }
                break;
            default:
                break;
        }
    }

    if (attr_count == 0) return -1;
    out->smart_ok = 1;

    /* Hitung skor kesehatan 0..100% ala Hard Disk Sentinel */
    int score = 100;
    if (out->is_ssd && out->ssd_life_pct >= 0 && out->ssd_life_pct < score) {
        score = out->ssd_life_pct;
    }

    /* Penalti sektor rusak / pending / uncorrectable (penyebab utama PS3 lambat!) */
    uint64_t bad_total = out->reallocated_sectors + out->pending_sectors + out->offline_uncorrectable;
    if (out->reallocated_sectors > 0) {
        uint64_t pen = (out->reallocated_sectors >= 100) ? 75 : (out->reallocated_sectors * 2);
        if (pen < 10) pen = 10;
        score -= (int)pen;
    }
    if (out->pending_sectors > 0) {
        uint64_t pen = (out->pending_sectors >= 50) ? 70 : (out->pending_sectors * 3);
        if (pen < 15) pen = 15;
        score -= (int)pen;
    }
    if (out->offline_uncorrectable > 0) {
        uint64_t pen = (out->offline_uncorrectable >= 50) ? 70 : (out->offline_uncorrectable * 3);
        if (pen < 15) pen = 15;
        score -= (int)pen;
    }
    if (out->uncorrectable_errors > 0) score -= 12;
    if (out->spin_retry_count > 0)     score -= 15;
    if (out->crc_errors > 10)          score -= 5;

    if (out->thresh_breached && score > 20) score = 20;
    if (score < 0)   score = 0;
    if (score > 100) score = 100;
    out->health_pct = score;

    int temp_hot = (out->temp_c >= (out->is_ssd ? 65 : 55));

    if (out->thresh_breached || score <= 40 || out->pending_sectors >= 16 || out->reallocated_sectors >= 64) {
        out->status = HDD_STATUS_FAIL;
        snprintf(out->status_label, sizeof(out->status_label), "KRITIS / SEKARAT");
        snprintf(out->note, sizeof(out->note),
                 "Terdeteksi %llu sektor bermasalah! Penyebab copy/hapus sangat lambat, segera ganti HDD.",
                 (unsigned long long)bad_total);
    } else if (bad_total > 0 || out->spin_retry_count > 0 || out->uncorrectable_errors > 0 ||
               out->worst_breached || temp_hot || score < 85) {
        out->status = HDD_STATUS_WARN;
        snprintf(out->status_label, sizeof(out->status_label), "PERINGATAN");
        if (bad_total > 0) {
            snprintf(out->note, sizeof(out->note),
                     "Ada %llu bad/pending sector. Proses copy/hapus bisa melambat, pantau atau ganti HDD.",
                     (unsigned long long)bad_total);
        } else if (temp_hot) {
            snprintf(out->note, sizeof(out->note),
                     "Suhu %s tinggi (%d C). Cek kipas & sirkulasi udara PS3.",
                     out->is_ssd ? "SSD" : "HDD", out->temp_c);
        } else {
            snprintf(out->note, sizeof(out->note),
                     "Terdeteksi error/penurunan performa drive. Disarankan tes kecepatan HDD.");
        }
    } else {
        out->status = HDD_STATUS_OK;
        snprintf(out->status_label, sizeof(out->status_label), "SEHAT (OK)");
        snprintf(out->note, sizeof(out->note),
                 "%s sehat, 0 bad sector. Siap untuk copy & main game dengan lancar.",
                 out->is_ssd ? "SSD" : "Hardisk");
    }

    snprintf(out->diag_code, sizeof(out->diag_code), "SMART OK (%d atribut)", attr_count);
    return 0;
}

/* =========================================================================
 * LV2 STORAGE SYSCALLS (READ-ONLY) + FREEZE JOURNAL PROTECTION
 * ========================================================================= */
#ifdef __lv2ppu__

#define ATA_HDD_DEV_ID 0x0101000000000007ULL
#define LV1_CMD_ATA    2
#define PROTO_PIO_IN   1
#define DIR_READ       1

typedef struct {
    uint16_t features, sector_count, lba_low, lba_mid, lba_high;
    uint8_t  device, command;
    uint32_t is_ext, proto, in_out, size;
    uint32_t pad;
} __attribute__((packed)) Lv1AtaBlock32;

static uint8_t g_ata_buf[512] __attribute__((aligned(128)));

static s32 lv2_storage_open(u64 dev, u32 *handle) {
    lv2syscall4(600, dev, 0, (u64)handle, 0);
    return_to_user_prog(s32);
}

static s32 lv2_storage_close(u32 handle) {
    lv2syscall1(601, handle);
    return_to_user_prog(s32);
}

static s32 lv2_storage_get_device_info(u64 dev, void *info) {
    lv2syscall2(609, dev, (u64)info);
    return_to_user_prog(s32);
}

static s32 lv2_storage_exec_cmd(u32 h, u64 cmd, void *in, u64 inlen, void *out, u64 outlen, u64 *status) {
    lv2syscall7(616, h, cmd, (u64)in, inlen, (u64)out, outlen, (u64)status);
    return_to_user_prog(s32);
}

static s32 send_ata_read(u32 handle, uint16_t features, uint16_t count, uint8_t command) {
    Lv1AtaBlock32 blk;
    memset(&blk, 0, sizeof(blk));
    blk.features     = features;
    blk.sector_count = count;
    if (command == 0xB0) {
        blk.lba_mid  = 0x4F;
        blk.lba_high = 0xC2;
    }
    blk.command = command;
    blk.proto   = PROTO_PIO_IN;
    blk.in_out  = DIR_READ;
    blk.size    = 512;

    u64 status = 0;
    memset(g_ata_buf, 0, sizeof(g_ata_buf));
    return lv2_storage_exec_cmd(handle, LV1_CMD_ATA, &blk, 32, g_ata_buf, 512, &status);
}

static int journal_check_frozen(void) {
    s32 fd = -1;
    if (sysLv2FsOpen(SMART_JOURNAL_PATH, SYS_O_RDONLY, &fd, 0, NULL, 0) != 0) return 0;
    char buf[128];
    u64 nr = 0;
    memset(buf, 0, sizeof(buf));
    sysLv2FsRead(fd, buf, sizeof(buf) - 1, &nr);
    sysLv2FsClose(fd);
    return (strncmp(buf, "START", 5) == 0) ? 1 : 0;
}

static void journal_write_state(const char *state) {
    s32 fd = -1;
    if (sysLv2FsOpen(SMART_JOURNAL_PATH, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) == 0) {
        u64 nw = 0;
        sysLv2FsWrite(fd, state, strlen(state), &nw);
        sysLv2FsFsync(fd);
        sysLv2FsClose(fd);
    }
}

void hdd_health_clear_journal(void) {
    sysLv2FsUnlink(SMART_JOURNAL_PATH);
}

void hdd_health_read(HddHealthInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->temp_c = -1;
    out->power_on_hours = UINT64_MAX;
    out->ssd_life_pct = -1;
    out->health_pct = -1;
    out->status = HDD_STATUS_UNKNOWN;
    snprintf(out->model, sizeof(out->model), "PS3 Internal Drive");
    snprintf(out->status_label, sizeof(out->status_label), "TIDAK TERBACA");

    /* Cek kapasitas via syscall 609 terlebih dahulu (aman) */
    uint8_t devinfo[128] __attribute__((aligned(16)));
    memset(devinfo, 0, sizeof(devinfo));
    if (lv2_storage_get_device_info(ATA_HDD_DEV_ID, devinfo) == 0) {
        uint64_t sectors = 0;
        uint32_t sec_sz  = 512;
        memcpy(&sectors, devinfo + 0x28, 8);
        memcpy(&sec_sz,  devinfo + 0x30, 4);
        if (sec_sz == 0) sec_sz = 512;
        if (sectors > 0) out->capacity_bytes = sectors * (uint64_t)sec_sz;
    }

    if (journal_check_frozen()) {
        out->frozen_skipped = 1;
        snprintf(out->diag_code, sizeof(out->diag_code), "SMART dilewati (proteksi freeze)");
        snprintf(out->note, sizeof(out->note),
                 "Pembacaan SMART pernah gagal/freeze di mesin ini. Gunakan Tes Kecepatan HDD di bawah.");
        return;
    }

    journal_write_state("START_OPEN\n");
    u32 handle = 0;
    s32 rc = lv2_storage_open(ATA_HDD_DEV_ID, &handle);
    if (rc != 0) {
        journal_write_state("DONE_OPEN_FAIL\n");
        snprintf(out->diag_code, sizeof(out->diag_code), "storage_open rc=0x%08X", (unsigned)rc);
        snprintf(out->note, sizeof(out->note),
                 "Akses SMART ditolak firmware. Gunakan Tes Kecepatan HDD untuk cek performa drive.");
        return;
    }

    uint8_t id_sec[512], smart_sec[512], thresh_sec[512];
    int have_id = 0, have_smart = 0, have_thresh = 0;

    journal_write_state("START_IDENTIFY\n");
    rc = send_ata_read(handle, 0, 1, 0xEC); /* ATA IDENTIFY DEVICE */
    if (rc == 0) {
        memcpy(id_sec, g_ata_buf, 512);
        have_id = 1;
    }

    if (have_id) {
        journal_write_state("START_SMART\n");
        rc = send_ata_read(handle, 0xD0, 1, 0xB0); /* SMART READ DATA */
        if (rc == 0) {
            memcpy(smart_sec, g_ata_buf, 512);
            have_smart = 1;
        }
        if (have_smart) {
            if (send_ata_read(handle, 0xD1, 1, 0xB0) == 0) { /* SMART READ THRESHOLDS */
                memcpy(thresh_sec, g_ata_buf, 512);
                have_thresh = 1;
            }
        }
    }

    lv2_storage_close(handle);
    journal_write_state("DONE_OK\n");

    if (have_id && have_smart) {
        if (hdd_health_parse_buffers(id_sec, smart_sec, have_thresh ? thresh_sec : NULL, out) != 0) {
            snprintf(out->diag_code, sizeof(out->diag_code), "SMART kosong");
            snprintf(out->note, sizeof(out->note),
                     "Drive terbaca tetapi tidak mengirim data SMART. Gunakan Tes Kecepatan HDD.");
        }
    } else if (have_id) {
        hdd_health_parse_buffers(id_sec, NULL, NULL, out);
        snprintf(out->diag_code, sizeof(out->diag_code), "SMART rc=0x%08X", (unsigned)rc);
        snprintf(out->note, sizeof(out->note),
                 "Model drive terbaca, namun SMART tidak didukung. Jalankan Tes Kecepatan HDD.");
    } else {
        snprintf(out->diag_code, sizeof(out->diag_code), "IDENTIFY rc=0x%08X", (unsigned)rc);
        snprintf(out->note, sizeof(out->note),
                 "Perintah SMART tidak didukung di PS3 ini. Jalankan Tes Kecepatan HDD di bawah.");
    }
}

#else

void hdd_health_clear_journal(void) {}

void hdd_health_read(HddHealthInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->temp_c = -1;
    out->power_on_hours = UINT64_MAX;
    out->ssd_life_pct = -1;
    out->health_pct = -1;
    out->status = HDD_STATUS_UNKNOWN;
    snprintf(out->model, sizeof(out->model), "Host Test Mode");
    snprintf(out->status_label, sizeof(out->status_label), "TIDAK TERBACA");
    snprintf(out->note, sizeof(out->note), "Hanya tersedia saat dijalankan di konsol PS3.");
}

#endif

/* =========================================================================
 * TES KECEPATAN HDD INTERNAL (32 MB Write + Read + Hapus Otomatis)
 * ========================================================================= */
int hdd_health_run_speed_test(HddHealthInfo *info, BenchStepCallback on_step) {
    if (!info) return -1;
    uint8_t *buf = (uint8_t *)memalign(64, BENCH_CHUNK_SIZE);
    if (!buf) buf = (uint8_t *)malloc(BENCH_CHUNK_SIZE);
    if (!buf) return -1;

    for (size_t i = 0; i < BENCH_CHUNK_SIZE; i += 4) {
        buf[i] = 0x5A; buf[i + 1] = 0xA5; buf[i + 2] = (uint8_t)(i >> 8); buf[i + 3] = 0x3C;
    }

    uint64_t total_bytes = (uint64_t)HDD_BENCH_MB * (uint64_t)BENCH_CHUNK_SIZE;
    double w_mbps = 0.0, r_mbps = 0.0;
    int ok = 0;

#ifdef __lv2ppu__
    s32 fd = -1;
    if (sysLv2FsOpen(HDD_BENCH_PATH, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) == 0) {
        double t0 = bench_time_sec();
        int w_ok = 1;
        for (int i = 0; i < HDD_BENCH_MB; i++) {
            u64 nw = 0;
            if (sysLv2FsWrite(fd, buf, BENCH_CHUNK_SIZE, &nw) != 0 || nw != BENCH_CHUNK_SIZE) {
                w_ok = 0; break;
            }
            if (on_step && ((i & 3) == 0 || i == HDD_BENCH_MB - 1)) {
                on_step("Menguji kecepatan TULIS (Write) HDD Internal...", "Menulis 32 MB ke /dev_hdd0/tmp", ((i + 1) * 50) / HDD_BENCH_MB);
            }
        }
        sysLv2FsFsync(fd);
        sysLv2FsClose(fd);
        double dt = bench_time_sec() - t0;
        if (w_ok && dt > 0.001) w_mbps = ((double)total_bytes / (1024.0 * 1024.0)) / dt;

        if (w_ok && sysLv2FsOpen(HDD_BENCH_PATH, SYS_O_RDONLY, &fd, 0, NULL, 0) == 0) {
            double t1 = bench_time_sec();
            int r_ok = 1;
            for (int i = 0; i < HDD_BENCH_MB; i++) {
                u64 nr = 0;
                if (sysLv2FsRead(fd, buf, BENCH_CHUNK_SIZE, &nr) != 0 || nr == 0) {
                    r_ok = 0; break;
                }
                if (on_step && ((i & 3) == 0 || i == HDD_BENCH_MB - 1)) {
                    on_step("Menguji kecepatan BACA (Read) HDD Internal...", "Membaca 32 MB dari /dev_hdd0/tmp", 50 + ((i + 1) * 50) / HDD_BENCH_MB);
                }
            }
            sysLv2FsClose(fd);
            double dt2 = bench_time_sec() - t1;
            if (r_ok && dt2 > 0.001) {
                r_mbps = ((double)total_bytes / (1024.0 * 1024.0)) / dt2;
                ok = 1;
            }
        }
        sysLv2FsUnlink(HDD_BENCH_PATH);
    }
#else
    (void)on_step;
    (void)total_bytes;
#endif

    free(buf);
    if (!ok) return -1;

    info->has_speed  = 1;
    info->write_mbps = w_mbps;
    info->read_mbps  = r_mbps;
    int has_bad_sec = (info->smart_ok &&
                       (info->reallocated_sectors > 0 || info->pending_sectors > 0 || info->offline_uncorrectable > 0));
    if (w_mbps >= 18.0 && r_mbps >= 25.0) {
        snprintf(info->speed_verdict, sizeof(info->speed_verdict), "CEPAT / NORMAL (HDD responsif, siap copy kencang)");
    } else if (w_mbps >= 10.0 && r_mbps >= 15.0) {
        snprintf(info->speed_verdict, sizeof(info->speed_verdict), "CUKUP (Normal untuk HDD 5400 RPM; copy ~10-16 MB/s)");
    } else if (has_bad_sec) {
        snprintf(info->speed_verdict, sizeof(info->speed_verdict), "LAMBAT! HDD lemah & terdeteksi bad sector (disarankan ganti HDD)");
    } else {
        snprintf(info->speed_verdict, sizeof(info->speed_verdict), "LAMBAT! SMART 0 bad sector, tapi mekanik HDD mulai lemah/delay atau terfragmentasi");
    }
    return 0;
}

/* =========================================================================
 * TES KECEPATAN USB (NTFS, EXT, DAN FAT32)
 * ========================================================================= */
void usb_speed_classify(double read_mbps, int *rating_out,
                        char *title_out, size_t title_len,
                        char *desc_out, size_t desc_len) {
    int rating;
    const char *title;
    const char *desc;

    if (read_mbps >= 15.0) {
        rating = USB_SPEED_OPTIMAL;
        title  = "MAKSIMAL (USB 2.0 OPTIMAL)";
        desc   = "USB terpasang sempurna dengan kecepatan maksimal! Siap untuk copy game cepat.";
    } else if (read_mbps >= 8.0) {
        rating = USB_SPEED_NORMAL;
        title  = "NORMAL / CUKUP";
        desc   = "Kecepatan cukup baik. Jika biasanya lebih cepat, coba rapikan colokan kabel USB.";
    } else {
        rating = USB_SPEED_SLOW;
        title  = "LAMBAT! CEK COLOKAN / KABEL USB";
        desc   = "Kecepatan terlalu rendah (kemungkinan longgar/USB 1.1). Cabut & pasang ulang sebelum copy!";
    }

    if (rating_out) *rating_out = rating;
    if (title_out && title_len > 0) snprintf(title_out, title_len, "%s", title);
    if (desc_out && desc_len > 0)   snprintf(desc_out, desc_len, "%s", desc);
}

#ifdef USE_NTFS
static int is_ntfs_like(const char *path) {
    if (!path || ntfsro_is_path(path)) return 0;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    return (strncmp(p, "ntfs", 4) == 0 || strncmp(p, "ext", 3) == 0);
}

static void norm_ntfs_path(const char *path, char *out, size_t out_len) {
    const char *p = (path[0] == '/') ? (path + 1) : path;
    size_t plen = strlen(p);
    if (plen > 0 && p[plen - 1] == ':') snprintf(out, out_len, "%s/", p);
    else                                snprintf(out, out_len, "%s", p);
}
#endif

/* Cari file terbesar (>= 4 MB, idealnya >= 32 MB) hingga kedalaman 2 folder agar tes 100% read-only */
static void find_large_file_on_usb(const char *dir, int depth,
                                   char *best_path, size_t best_len,
                                   char *best_name, size_t name_len,
                                   uint64_t *best_size) {
    if (depth > 2 || *best_size >= (uint64_t)USB_READ_BENCH_MB * 1024ULL * 1024ULL) return;
    FileEntry *entries = (FileEntry *)calloc(128, sizeof(FileEntry));
    if (!entries) return;

    int n = fs_list_dir(dir, entries, 128);
    size_t dl = strlen(dir);
    const char *sep = (dl > 0 && dir[dl - 1] == '/') ? "" : "/";

    /* Cek file di level ini dulu */
    for (int i = 0; i < n; i++) {
        if (!entries[i].is_dir && entries[i].size > *best_size) {
            *best_size = entries[i].size;
            snprintf(best_path, best_len, "%s%s%s", dir, sep, entries[i].name);
            snprintf(best_name, name_len, "%s", entries[i].name);
            if (*best_size >= (uint64_t)USB_READ_BENCH_MB * 1024ULL * 1024ULL) {
                free(entries);
                return;
            }
        }
    }

    /* Jika belum ketemu file >= 32 MB, cari di subfolder (maks 8 subfolder pertama) */
    if (depth < 2) {
        int sub_checked = 0;
        for (int i = 0; i < n && sub_checked < 8; i++) {
            if (!entries[i].is_dir) continue;
            if (entries[i].name[0] == '.' || strcasecmp(entries[i].name, "$RECYCLE.BIN") == 0 ||
                strcasecmp(entries[i].name, "System Volume Information") == 0) continue;
            char sub[MAX_PATH_LEN];
            snprintf(sub, sizeof(sub), "%s%s%s", dir, sep, entries[i].name);
            find_large_file_on_usb(sub, depth + 1, best_path, best_len, best_name, name_len, best_size);
            sub_checked++;
            if (*best_size >= (uint64_t)USB_READ_BENCH_MB * 1024ULL * 1024ULL) break;
        }
    }
    free(entries);
}

int usb_speed_test_run(const char *dev_label, const char *dev_tag, const char *dev_path,
                       UsbSpeedResult *out, BenchStepCallback on_step) {
    if (!dev_path || !out) return -1;
    memset(out, 0, sizeof(*out));
    snprintf(out->device_label, sizeof(out->device_label), "%s", dev_label ? dev_label : dev_path);
    snprintf(out->device_tag,   sizeof(out->device_tag),   "%s", dev_tag   ? dev_tag   : "USB");
    snprintf(out->device_path,  sizeof(out->device_path),  "%s", dev_path);

    uint8_t *buf = (uint8_t *)memalign(64, BENCH_CHUNK_SIZE);
    if (!buf) buf = (uint8_t *)malloc(BENCH_CHUNK_SIZE);
    if (!buf) return -1;

    if (on_step) on_step("Mencari sampel file di USB...", out->device_label, 5);

    char sample_path[MAX_PATH_LEN] = "";
    char sample_name[256] = "";
    uint64_t sample_size = 0;
    find_large_file_on_usb(dev_path, 0, sample_path, sizeof(sample_path), sample_name, sizeof(sample_name), &sample_size);

    const uint64_t min_read_sample = 4ULL * 1024ULL * 1024ULL;
    const uint64_t max_read_bytes  = (uint64_t)USB_READ_BENCH_MB * 1024ULL * 1024ULL;

    int is_ntfs   = 0;
    int is_exfat  = fs_is_exfat_path(dev_path);
    int is_ntfsro = ntfsro_is_path(dev_path);
#ifdef USE_NTFS
    is_ntfs = is_ntfs_like(dev_path);
#endif

    if (sample_size >= min_read_sample && sample_path[0] != '\0') {
        /* Mode 1 (Utama): Read-Only langsung dari file game/besar yang ada di USB */
        uint64_t target = (sample_size > max_read_bytes) ? max_read_bytes : sample_size;
        (void)target;
        uint64_t done = 0;
        double t0 = bench_time_sec();
        int ok = 0;

#ifdef USE_NTFS
        if (is_ntfs) {
            char npath[MAX_PATH_LEN];
            norm_ntfs_path(sample_path, npath, sizeof(npath));
            int fd = ps3ntfs_open(npath, O_RDONLY, 0);
            if (fd >= 0) {
                t0 = bench_time_sec();
                while (done < target) {
                    size_t want = (size_t)((target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done));
                    ssize_t nr = ps3ntfs_read(fd, (char *)buf, want);
                    if (nr <= 0) break;
                    done += (uint64_t)nr;
                    if (on_step) {
                        int pct = 10 + (int)((done * 90ULL) / target);
                        on_step("Mengukur kecepatan BACA USB (Read-Only)...", sample_name, pct > 100 ? 100 : pct);
                    }
                }
                ps3ntfs_close(fd);
                ok = (done >= min_read_sample);
            }
        }
#endif
        if (is_ntfsro) {
            NtfsRoFile *rf = ntfsro_open(sample_path);
            if (rf) {
                t0 = bench_time_sec();
                while (done < target) {
                    size_t want = (size_t)((target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done));
                    int64_t nr = ntfsro_read(rf, buf, want);
                    if (nr <= 0) break;
                    done += (uint64_t)nr;
                    if (on_step) {
                        int pct = 10 + (int)((done * 90ULL) / target);
                        on_step("Mengukur kecepatan BACA USB (Read-Only)...", sample_name, pct > 100 ? 100 : pct);
                    }
                }
                ntfsro_close(rf);
                ok = (done >= min_read_sample);
            }
        }
#ifdef USE_EXFAT
        if (is_exfat) {
            char fpath[MAX_PATH_LEN];
            if (fs_exfat_resolve_path(sample_path, fpath, sizeof(fpath)) == 0) {
                FIL *ff = (FIL *)malloc(sizeof(FIL));
                if (ff && f_open(ff, fpath, FA_READ) == FR_OK) {
                t0 = bench_time_sec();
                    t0 = bench_time_sec();
                    while (done < target) {
                        UINT want = (UINT)((target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done));
                        UINT nr = 0;
                        if (f_read(ff, buf, want, &nr) != FR_OK || nr == 0) break;
                        done += (uint64_t)nr;
                        if (on_step) {
                            int pct = 10 + (int)((done * 90ULL) / target);
                            on_step("Mengukur kecepatan BACA USB (Read-Only)...", sample_name, pct > 100 ? 100 : pct);
                        }
                    }
                    f_close(ff);
                    ok = (done >= min_read_sample);
                }
                free(ff);
            }
        }
#endif
        if (!is_ntfs && !is_exfat && !is_ntfsro) {
#ifdef __lv2ppu__
            s32 fd = -1;
            if (sysLv2FsOpen(sample_path, SYS_O_RDONLY, &fd, 0, NULL, 0) == 0) {
            t0 = bench_time_sec();
                while (done < target) {
                    u64 want = (target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done);
                    u64 nr = 0;
                    if (sysLv2FsRead(fd, buf, want, &nr) != 0 || nr == 0) break;
                    done += nr;
                    if (on_step) {
                        int pct = 10 + (int)((done * 90ULL) / target);
                        on_step("Mengukur kecepatan BACA USB (Read-Only)...", sample_name, pct > 100 ? 100 : pct);
                    }
                }
                sysLv2FsClose(fd);
                ok = (done >= min_read_sample);
            }
#endif
        }

        double dt = bench_time_sec() - t0;
        if (ok && dt > 0.001) {
            out->ok = 1;
            out->used_temp_write = 0;
            out->tested_bytes = done;
            out->read_mbps = ((double)done / (1024.0 * 1024.0)) / dt;
            snprintf(out->test_file, sizeof(out->test_file), "%s", sample_name);
            usb_speed_classify(out->read_mbps, &out->rating,
                               out->verdict_title, sizeof(out->verdict_title),
                               out->verdict_desc, sizeof(out->verdict_desc));
            free(buf);
            return 0;
        }
    }

    /* Mode 2 (Fallback jika USB kosong / tidak ada file >= 4 MB): Temp Write + Read 16 MB */
    for (size_t i = 0; i < BENCH_CHUNK_SIZE; i += 4) {
        buf[i] = 0xAA; buf[i + 1] = 0x55; buf[i + 2] = (uint8_t)(i >> 8); buf[i + 3] = 0xF0;
    }
    char tmp_path[MAX_PATH_LEN];
    size_t pl = strlen(dev_path);
    snprintf(tmp_path, sizeof(tmp_path), (pl > 0 && dev_path[pl - 1] == '/') ? "%snasiva_usb_bench.tmp" : "%s/nasiva_usb_bench.tmp", dev_path);

    uint64_t total = (uint64_t)USB_TEMP_BENCH_MB * (uint64_t)BENCH_CHUNK_SIZE;
    double w_mbps = 0.0, r_mbps = 0.0;
    int ok = 0;

#ifdef USE_NTFS
    if (is_ntfs) {
        char ntmp[MAX_PATH_LEN];
        norm_ntfs_path(tmp_path, ntmp, sizeof(ntmp));
        int fd = ps3ntfs_open(ntmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd >= 0) {
            double t0 = bench_time_sec();
            int w_ok = 1;
            for (int i = 0; i < USB_TEMP_BENCH_MB; i++) {
                if (ps3ntfs_write(fd, (const char *)buf, BENCH_CHUNK_SIZE) != BENCH_CHUNK_SIZE) { w_ok = 0; break; }
                if (on_step) on_step("Mengukur Write USB (16 MB temp)...", out->device_label, ((i + 1) * 50) / USB_TEMP_BENCH_MB);
            }
            ps3ntfs_close(fd);
            double dt0 = bench_time_sec() - t0;
            if (w_ok && dt0 > 0.001) w_mbps = ((double)total / (1024.0 * 1024.0)) / dt0;

            if (w_ok) {
                fd = ps3ntfs_open(ntmp, O_RDONLY, 0);
                if (fd >= 0) {
                    double t1 = bench_time_sec();
                    int r_ok = 1;
                    for (int i = 0; i < USB_TEMP_BENCH_MB; i++) {
                        if (ps3ntfs_read(fd, (char *)buf, BENCH_CHUNK_SIZE) <= 0) { r_ok = 0; break; }
                        if (on_step) on_step("Mengukur Read USB (16 MB temp)...", out->device_label, 50 + ((i + 1) * 50) / USB_TEMP_BENCH_MB);
                    }
                    ps3ntfs_close(fd);
                    double dt1 = bench_time_sec() - t1;
                    if (r_ok && dt1 > 0.001) {
                        r_mbps = ((double)total / (1024.0 * 1024.0)) / dt1;
                        ok = 1;
                    }
                }
            }
            ps3ntfs_unlink(ntmp);
        }
    }
#endif
#ifdef USE_EXFAT
    if (is_exfat) {
        char ftmp[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(tmp_path, ftmp, sizeof(ftmp)) == 0) {
            FIL *ff = (FIL *)malloc(sizeof(FIL));
            if (ff && f_open(ff, ftmp, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK) {
                double t0 = bench_time_sec();
                int w_ok = 1;
                for (int i = 0; i < USB_TEMP_BENCH_MB; i++) {
                    UINT nw = 0;
                    if (f_write(ff, buf, BENCH_CHUNK_SIZE, &nw) != FR_OK || nw != BENCH_CHUNK_SIZE) { w_ok = 0; break; }
                    if (on_step) on_step("Mengukur Write USB (16 MB temp)...", out->device_label, ((i + 1) * 50) / USB_TEMP_BENCH_MB);
                }
                f_close(ff);
                double dt0 = bench_time_sec() - t0;
                if (w_ok && dt0 > 0.001) w_mbps = ((double)total / (1024.0 * 1024.0)) / dt0;
                if (w_ok && f_open(ff, ftmp, FA_READ) == FR_OK) {
                    double t1 = bench_time_sec();
                    int r_ok = 1;
                    for (int i = 0; i < USB_TEMP_BENCH_MB; i++) {
                        UINT nr = 0;
                        if (f_read(ff, buf, BENCH_CHUNK_SIZE, &nr) != FR_OK || nr == 0) { r_ok = 0; break; }
                        if (on_step) on_step("Mengukur Read USB (16 MB temp)...", out->device_label, 50 + ((i + 1) * 50) / USB_TEMP_BENCH_MB);
                    }
                    f_close(ff);
                    double dt1 = bench_time_sec() - t1;
                    if (r_ok && dt1 > 0.001) {
                        r_mbps = ((double)total / (1024.0 * 1024.0)) / dt1;
                        ok = 1;
                    }
                }
                f_unlink(ftmp);
            }
            free(ff);
        }
    }
#endif
    if (!is_ntfs && !is_exfat && !is_ntfsro) {
#ifdef __lv2ppu__
        s32 fd = -1;
        if (sysLv2FsOpen(tmp_path, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, 0666, NULL, 0) == 0) {
            double t0 = bench_time_sec();
            int w_ok = 1;
            for (int i = 0; i < USB_TEMP_BENCH_MB; i++) {
                u64 nw = 0;
                if (sysLv2FsWrite(fd, buf, BENCH_CHUNK_SIZE, &nw) != 0 || nw != BENCH_CHUNK_SIZE) { w_ok = 0; break; }
                if (on_step) on_step("Mengukur Write USB (16 MB temp)...", out->device_label, ((i + 1) * 50) / USB_TEMP_BENCH_MB);
            }
            sysLv2FsFsync(fd);
            sysLv2FsClose(fd);
            double dt0 = bench_time_sec() - t0;
            if (w_ok && dt0 > 0.001) w_mbps = ((double)total / (1024.0 * 1024.0)) / dt0;

            if (w_ok && sysLv2FsOpen(tmp_path, SYS_O_RDONLY, &fd, 0, NULL, 0) == 0) {
                double t1 = bench_time_sec();
                int r_ok = 1;
                for (int i = 0; i < USB_TEMP_BENCH_MB; i++) {
                    u64 nr = 0;
                    if (sysLv2FsRead(fd, buf, BENCH_CHUNK_SIZE, &nr) != 0 || nr == 0) { r_ok = 0; break; }
                    if (on_step) on_step("Mengukur Read USB (16 MB temp)...", out->device_label, 50 + ((i + 1) * 50) / USB_TEMP_BENCH_MB);
                }
                sysLv2FsClose(fd);
                double dt1 = bench_time_sec() - t1;
                if (r_ok && dt1 > 0.001) {
                    r_mbps = ((double)total / (1024.0 * 1024.0)) / dt1;
                    ok = 1;
                }
            }
            sysLv2FsUnlink(tmp_path);
        }
#endif
    }

    free(buf);
    if (!ok) return -1;

    out->ok = 1;
    out->used_temp_write = 1;
    out->tested_bytes = total;
    out->write_mbps = w_mbps;
    out->read_mbps  = r_mbps;
    snprintf(out->test_file, sizeof(out->test_file), "File uji sementara (16 MB)");
    usb_speed_classify(out->read_mbps, &out->rating,
                       out->verdict_title, sizeof(out->verdict_title),
                       out->verdict_desc, sizeof(out->verdict_desc));
    return 0;
}

/* Tes cepat 4 MB read-only pada USB agar header langsung menampilkan apakah USB terpasang sempurna */
int usb_quick_speed_probe(const char *dev_path, double *mbps_out, int *rating_out) {
    if (mbps_out) *mbps_out = 0.0;
    if (rating_out) *rating_out = -1;
    if (!dev_path || !dev_path[0]) return -1;

    char sample_path[MAX_PATH_LEN] = "";
    char sample_name[256] = "";
    uint64_t sample_size = 0;
    find_large_file_on_usb(dev_path, 0, sample_path, sizeof(sample_path), sample_name, sizeof(sample_name), &sample_size);

    const uint64_t min_sample = 2ULL * 1024ULL * 1024ULL;
    const uint64_t max_probe  = 8ULL * 1024ULL * 1024ULL;
    if (sample_size < min_sample || sample_path[0] == '\0') return -1;

    uint8_t *buf = (uint8_t *)memalign(64, BENCH_CHUNK_SIZE);
    if (!buf) buf = (uint8_t *)malloc(BENCH_CHUNK_SIZE);
    if (!buf) return -1;

    uint64_t target = (sample_size > max_probe) ? max_probe : sample_size;
    (void)target;
    uint64_t done = 0;
    double t0 = bench_time_sec();
    int ok = 0;

    int is_ntfs   = 0;
    int is_exfat  = fs_is_exfat_path(dev_path);
    int is_ntfsro = ntfsro_is_path(dev_path);
    if (is_ntfsro) {
        NtfsRoFile *rf = ntfsro_open(sample_path);
        if (rf) {
            t0 = bench_time_sec();
            while (done < target) {
                size_t want = (size_t)((target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done));
                int64_t nr = ntfsro_read(rf, buf, want);
                if (nr <= 0) break;
                done += (uint64_t)nr;
            }
            ntfsro_close(rf);
            ok = (done >= min_sample);
        }
    }
#ifdef USE_NTFS
    is_ntfs = is_ntfs_like(dev_path);
    if (is_ntfs) {
        char npath[MAX_PATH_LEN];
        norm_ntfs_path(sample_path, npath, sizeof(npath));
        int fd = ps3ntfs_open(npath, O_RDONLY, 0);
        if (fd >= 0) {
            t0 = bench_time_sec();
            while (done < target) {
                size_t want = (size_t)((target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done));
                ssize_t nr = ps3ntfs_read(fd, (char *)buf, want);
                if (nr <= 0) break;
                done += (uint64_t)nr;
            }
            ps3ntfs_close(fd);
            ok = (done >= min_sample);
        }
    }
#endif
#ifdef USE_EXFAT
    if (is_exfat) {
        char fpath[MAX_PATH_LEN];
        if (fs_exfat_resolve_path(sample_path, fpath, sizeof(fpath)) == 0) {
            FIL *ff = (FIL *)malloc(sizeof(FIL));
            if (ff && f_open(ff, fpath, FA_READ) == FR_OK) {
                while (done < target) {
                    UINT want = (UINT)((target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done));
                    UINT nr = 0;
                    if (f_read(ff, buf, want, &nr) != FR_OK || nr == 0) break;
                    done += (uint64_t)nr;
                }
                f_close(ff);
                ok = (done >= min_sample);
            }
            free(ff);
        }
    }
#endif
    if (!is_ntfs && !is_exfat && !is_ntfsro) {
#ifdef __lv2ppu__
        s32 fd = -1;
        if (sysLv2FsOpen(sample_path, SYS_O_RDONLY, &fd, 0, NULL, 0) == 0) {
            t0 = bench_time_sec();
            while (done < target) {
                u64 want = (target - done > BENCH_CHUNK_SIZE) ? BENCH_CHUNK_SIZE : (target - done);
                u64 nr = 0;
                if (sysLv2FsRead(fd, buf, want, &nr) != 0 || nr == 0) break;
                done += nr;
            }
            sysLv2FsClose(fd);
            ok = (done >= min_sample);
        }
#endif
    }

    double dt = bench_time_sec() - t0;
    free(buf);
    if (!ok || dt <= 0.001) return -1;

    double mbps = ((double)done / (1024.0 * 1024.0)) / dt;
    int rating = USB_SPEED_SLOW;
    usb_speed_classify(mbps, &rating, NULL, 0, NULL, 0);
    if (mbps_out) *mbps_out = mbps;
    if (rating_out) *rating_out = rating;
    return 0;
}
