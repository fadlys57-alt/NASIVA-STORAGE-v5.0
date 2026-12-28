/* =========================================================================
 * Native Read-Only NTFS Driver untuk PS3 (LV2 sys_storage, MBR & GPT)
 * Membaca partisi NTFS langsung lewat syscall LV2 600/601/602/609 tanpa
 * cek ketat $MFTMirr / $LogFile (seperti mmCM PFS Driver).
 * ========================================================================= */
#include "ps3_ntfs_ro.h"
#include "fs_ops.h"
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#ifdef __lv2ppu__
#include <ppu-lv2.h>
#include <sys/file.h>
#endif

#define NTFSRO_MAX_XFER_BYTES   (512U * 1024U) /* 512 KB per LV2 sys_storage_read (auto-fallback 256/128/64KB) */
#define NTFSRO_CACHE_SIZE       (512U * 1024U)

typedef struct {
    int64_t  lcn; /* -1 = sparse */
    uint64_t len; /* in clusters */
} NtfsRun;

typedef struct {
    int      active;
    int      port;
    uint64_t dev_id;
    uint32_t handle;
    uint32_t dev_sec_sz;
    uint32_t max_xfer_sec;
    uint64_t part_lba;       /* partition start in dev sectors */
    uint32_t bps;            /* NTFS bytes per sector */
    uint32_t spc;            /* NTFS sectors per cluster */
    uint32_t cluster_size;   /* bps * spc */
    uint32_t mft_rec_size;   /* typically 1024 */
    uint32_t idx_blk_size;   /* typically 4096 */
    uint64_t total_bytes;
    uint64_t mft_lcn;
    NtfsRun *mft_runs;
    int      mft_run_count;
    char     name[16];       /* "ntfsro0" .. "ntfsro7" */
} NtfsRoVol;

struct NtfsRoFile {
    int       vol_idx;
    int       is_resident;
    uint64_t  file_size;
    uint64_t  pos;
    uint8_t  *res_data;
    NtfsRun  *runs;
    int       run_count;
    /* Read-ahead sector cache for fast sequential ISO/PKG reads */
    uint8_t  *cache_buf;
    uint64_t  cache_off;
    uint32_t  cache_len;
};

static NtfsRoVol g_vols[MAX_NTFSRO_MOUNTS];
static int       g_vol_count = 0;

static inline uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static inline uint64_t ntfsro_usb_dev_id(int port) {
    return (port < 6) ? (0x10300000000000AULL + (uint64_t)port)
                      : (0x10300000000001FULL + (uint64_t)(port - 6));
}

#ifdef __lv2ppu__
static s32 ro_lv2_open(u64 dev, u32 *h) {
    lv2syscall4(600, dev, 0, (u64)h, 0);
    return_to_user_prog(s32);
}
static s32 ro_lv2_close(u32 h) {
    lv2syscall1(601, h);
    return_to_user_prog(s32);
}
static s32 ro_lv2_read(u32 h, u64 lba, u32 cnt, void *buf, u32 *nr) {
    lv2syscall7(602, h, 0, lba, cnt, (u64)buf, (u64)nr, 0);
    return_to_user_prog(s32);
}
static s32 ro_lv2_info(u64 dev, void *info) {
    lv2syscall2(609, dev, (u64)info);
    return_to_user_prog(s32);
}
#endif

static int raw_read_sectors_ex(uint32_t handle, uint32_t sec_sz, uint32_t *max_xfer_io,
                               uint64_t lba, uint32_t count, uint8_t *buf) {
#ifdef __lv2ppu__
    uint32_t cap = (max_xfer_io && *max_xfer_io > 0) ? *max_xfer_io : (NTFSRO_MAX_XFER_BYTES / (sec_sz ? sec_sz : 512U));
    if (cap == 0) cap = 128U;
    uint32_t min_cap = (64U * 1024U) / (sec_sz ? sec_sz : 512U);
    if (min_cap == 0) min_cap = 16U;

    uint32_t done = 0;
    while (done < count) {
        uint32_t chunk = count - done;
        if (chunk > cap) chunk = cap;
        u32 nr = 0;
        s32 rc = ro_lv2_read(handle, lba + done, chunk, buf + ((size_t)done * sec_sz), &nr);
        if (rc != 0 || nr == 0) {
            /* Auto-fallback: jika USB bridge menolak transfer >64 KB, turunkan setengah dan ulangi */
            if (chunk > min_cap) {
                cap = chunk / 2U;
                if (cap < min_cap) cap = min_cap;
                if (max_xfer_io) *max_xfer_io = cap;
                continue;
            }
            return -1;
        }
        done += (uint32_t)nr;
    }
    return 0;
#else
    (void)handle; (void)sec_sz; (void)max_xfer_io; (void)lba; (void)count; (void)buf;
    return -1;
#endif
}

static int raw_read_sectors(uint32_t handle, uint32_t sec_sz, uint64_t lba, uint32_t count, uint8_t *buf) {
    return raw_read_sectors_ex(handle, sec_sz, NULL, lba, count, buf);
}

/* Read arbitrary byte range relative to partition start (zero-copy DMA jika aligned!) */
static int vol_read_bytes(const NtfsRoVol *v_in, uint64_t part_off, uint32_t len, uint8_t *out) {
    NtfsRoVol *v = (NtfsRoVol *)v_in;
    if (!v || !v->active || len == 0) return 0;
    uint32_t ssz = v->dev_sec_sz;
    uint64_t start_sec = part_off / ssz;
    uint32_t lead_off  = (uint32_t)(part_off % ssz);
    uint32_t total_sec = (uint32_t)((lead_off + len + ssz - 1U) / ssz);

    /* Fast path: zero malloc, zero memcpy, zero free untuk bacaan ISO/PKG/benchmark */
    if (lead_off == 0 && (len % ssz) == 0 && (((uintptr_t)out & 15U) == 0)) {
        return raw_read_sectors_ex(v->handle, ssz, &v->max_xfer_sec,
                                   v->part_lba + start_sec, total_sec, out);
    }

    uint8_t *tmp = (uint8_t *)malloc((size_t)total_sec * ssz + 32U);
    if (!tmp) return -1;
    uint8_t *aligned = (uint8_t *)(((uintptr_t)tmp + 15U) & ~(uintptr_t)15U);

    int rc = raw_read_sectors_ex(v->handle, ssz, &v->max_xfer_sec,
                                 v->part_lba + start_sec, total_sec, aligned);
    if (rc == 0) {
        memcpy(out, aligned + lead_off, len);
    }
    free(tmp);
    return rc;
}

static int apply_usa_fixup(uint8_t *buf, uint32_t size) {
    if (size < 512U) return -1;
    uint16_t usa_off = rd_le16(buf + 4);
    uint16_t usa_cnt = rd_le16(buf + 6);
    if (usa_cnt < 2U || (uint32_t)usa_off + (uint32_t)usa_cnt * 2U > size) return 0;
    for (uint16_t i = 1; i < usa_cnt; i++) {
        uint32_t pos = (uint32_t)i * 512U - 2U;
        if (pos + 2U > size) break;
        buf[pos]     = buf[usa_off + i * 2U];
        buf[pos + 1] = buf[usa_off + i * 2U + 1U];
    }
    return 0;
}

/* Decode NTFS mapping pairs (data runs) and append to *runs_io */
static int parse_data_runs(const uint8_t *p, const uint8_t *end, NtfsRun **runs_io, int *cnt_io) {
    int64_t cur_lcn = 0;
    while (p < end && *p != 0) {
        uint8_t h = *p++;
        uint8_t len_sz = h & 0x0FU;
        uint8_t off_sz = (h >> 4) & 0x0FU;
        if (len_sz == 0 || len_sz > 8 || off_sz > 8 || p + len_sz + off_sz > end) break;

        uint64_t rlen = 0;
        for (uint8_t i = 0; i < len_sz; i++) {
            rlen |= ((uint64_t)p[i]) << (8U * i);
        }
        p += len_sz;

        int64_t lcn = -1;
        if (off_sz > 0) {
            uint64_t raw = 0;
            for (uint8_t i = 0; i < off_sz; i++) {
                raw |= ((uint64_t)p[i]) << (8U * i);
            }
            if (p[off_sz - 1] & 0x80U) {
                for (uint8_t i = off_sz; i < 8; i++) {
                    raw |= 0xFFULL << (8U * i);
                }
            }
            cur_lcn += (int64_t)raw;
            lcn = cur_lcn;
            p += off_sz;
        }

        NtfsRun *nr = (NtfsRun *)realloc(*runs_io, (size_t)(*cnt_io + 1) * sizeof(NtfsRun));
        if (!nr) return -1;
        *runs_io = nr;
        nr[*cnt_io].lcn = lcn;
        nr[*cnt_io].len = rlen;
        (*cnt_io)++;
    }
    return 0;
}

/* Read arbitrary byte range from a list of NTFS data runs */
static int read_from_runs(const NtfsRoVol *v, const NtfsRun *runs, int run_cnt,
                          uint64_t offset, uint32_t len, uint8_t *out) {
    uint64_t cs = v->cluster_size;
    uint64_t cur_voff = 0;
    uint32_t done = 0;

    for (int i = 0; i < run_cnt && done < len; i++) {
        uint64_t rbytes = runs[i].len * cs;
        uint64_t want_off = offset + done;
        if (want_off >= cur_voff + rbytes) {
            cur_voff += rbytes;
            continue;
        }
        uint64_t in_run = want_off - cur_voff;
        uint64_t avail  = rbytes - in_run;
        uint32_t take   = len - done;
        if ((uint64_t)take > avail) take = (uint32_t)avail;

        if (runs[i].lcn < 0) {
            memset(out + done, 0, take);
        } else {
            uint64_t poff = (uint64_t)runs[i].lcn * cs + in_run;
            if (vol_read_bytes(v, poff, take, out + done) != 0) return -1;
        }
        done += take;
        cur_voff += rbytes;
    }
    if (done < len) memset(out + done, 0, len - done);
    return 0;
}

static int read_mft_record(const NtfsRoVol *v, uint64_t mft_no, uint8_t *rec_buf) {
    uint64_t off = mft_no * (uint64_t)v->mft_rec_size;
    int rc;
    if (v->mft_runs && v->mft_run_count > 0) {
        rc = read_from_runs(v, v->mft_runs, v->mft_run_count, off, v->mft_rec_size, rec_buf);
    } else {
        rc = vol_read_bytes(v, v->mft_lcn * v->cluster_size + off, v->mft_rec_size, rec_buf);
    }
    if (rc != 0) return -1;
    if (memcmp(rec_buf, "FILE", 4) != 0) return -1;
    apply_usa_fixup(rec_buf, v->mft_rec_size);
    return 0;
}

static void utf16le_to_utf8(const uint8_t *src, int chars, char *dst, size_t dst_sz) {
    size_t j = 0;
    for (int i = 0; i < chars && j + 4 < dst_sz; i++) {
        uint16_t ch = rd_le16(src + i * 2);
        if (ch == 0) break;
        if (ch < 0x80) {
            dst[j++] = (char)ch;
        } else if (ch < 0x800) {
            dst[j++] = (char)(0xC0 | (ch >> 6));
            dst[j++] = (char)(0x80 | (ch & 0x3F));
        } else {
            dst[j++] = (char)(0xE0 | (ch >> 12));
            dst[j++] = (char)(0x80 | ((ch >> 6) & 0x3F));
            dst[j++] = (char)(0x80 | (ch & 0x3F));
        }
    }
    dst[j] = '\0';
}

/* Collect all data runs (and resident data / size) for a given attribute type on an MFT record,
 * automatically following $ATTRIBUTE_LIST (0x20) extension records if present. */
typedef struct {
    int       found;
    int       is_resident;
    uint64_t  real_size;
    uint8_t  *res_buf;
    uint32_t  res_len;
    NtfsRun  *runs;
    int       run_count;
} AttrResult;

static void attr_result_free(AttrResult *ar) {
    if (!ar) return;
    free(ar->res_buf);
    free(ar->runs);
    memset(ar, 0, sizeof(*ar));
}

static void scan_record_for_attr(const uint8_t *rec, uint32_t rec_sz,
                                 uint32_t want_type, int require_unnamed, AttrResult *ar) {
    uint32_t off = rd_le16(rec + 0x14);
    while (off + 16U <= rec_sz) {
        uint32_t atype = rd_le32(rec + off);
        if (atype == 0xFFFFFFFFU) break;
        uint32_t alen = rd_le32(rec + off + 4);
        if (alen < 16U || off + alen > rec_sz) break;

        uint8_t non_res  = rec[off + 8];
        uint8_t name_len = rec[off + 9];
        if (atype == want_type && (!require_unnamed || name_len == 0)) {
            ar->found = 1;
            if (!non_res) {
                uint32_t vlen = rd_le32(rec + off + 16);
                uint16_t voff = rd_le16(rec + off + 20);
                if ((uint32_t)voff + vlen <= alen) {
                    ar->is_resident = 1;
                    ar->real_size   = vlen;
                    ar->res_len     = vlen;
                    free(ar->res_buf);
                    ar->res_buf = (uint8_t *)malloc(vlen > 0 ? vlen : 1);
                    if (ar->res_buf && vlen > 0) memcpy(ar->res_buf, rec + off + voff, vlen);
                }
            } else {
                uint64_t svcn = rd_le64(rec + off + 16);
                uint16_t roff = rd_le16(rec + off + 32);
                if (svcn == 0) {
                    ar->real_size = rd_le64(rec + off + 48);
                }
                if ((uint32_t)roff < alen) {
                    parse_data_runs(rec + off + roff, rec + off + alen, &ar->runs, &ar->run_count);
                }
            }
        }
        off += alen;
    }
}

static int load_attr_full(const NtfsRoVol *v, uint64_t mft_no,
                          uint32_t want_type, int require_unnamed, AttrResult *ar) {
    memset(ar, 0, sizeof(*ar));
    uint8_t *rec = (uint8_t *)malloc(v->mft_rec_size);
    if (!rec) return -1;
    if (read_mft_record(v, mft_no, rec) != 0) {
        free(rec);
        return -1;
    }

    /* Check if $ATTRIBUTE_LIST (0x20) exists */
    AttrResult alist;
    memset(&alist, 0, sizeof(alist));
    scan_record_for_attr(rec, v->mft_rec_size, 0x20U, 1, &alist);

    if (!alist.found) {
        scan_record_for_attr(rec, v->mft_rec_size, want_type, require_unnamed, ar);
        free(rec);
        return ar->found ? 0 : -1;
    }

    /* Load attribute list bytes (resident or non-resident) */
    uint8_t *al_bytes = NULL;
    uint32_t al_len   = 0;
    if (alist.is_resident && alist.res_buf) {
        al_bytes = alist.res_buf;
        al_len   = alist.res_len;
        alist.res_buf = NULL;
    } else if (alist.runs && alist.real_size > 0 && alist.real_size < 1024U * 1024U) {
        al_len = (uint32_t)alist.real_size;
        al_bytes = (uint8_t *)malloc(al_len);
        if (al_bytes && read_from_runs(v, alist.runs, alist.run_count, 0, al_len, al_bytes) != 0) {
            free(al_bytes);
            al_bytes = NULL;
        }
    }
    attr_result_free(&alist);

    if (!al_bytes) {
        scan_record_for_attr(rec, v->mft_rec_size, want_type, require_unnamed, ar);
        free(rec);
        return ar->found ? 0 : -1;
    }

    /* Walk attribute list entries in VCN order and collect matching records (deduped) */
    uint64_t seen_mft[64];
    int      seen_cnt = 0;
    uint32_t pos = 0;
    uint8_t *ext_rec = (uint8_t *)malloc(v->mft_rec_size);
    while (ext_rec && pos + 26U <= al_len) {
        uint32_t etype = rd_le32(al_bytes + pos);
        uint16_t elen  = rd_le16(al_bytes + pos + 4);
        uint8_t  enlen = al_bytes[pos + 6];
        if (elen < 26U || pos + elen > al_len) break;
        if (etype == want_type && (!require_unnamed || enlen == 0)) {
            uint64_t ref = rd_le64(al_bytes + pos + 16) & 0x0000FFFFFFFFFFFFULL;
            int dup = 0;
            for (int k = 0; k < seen_cnt; k++) {
                if (seen_mft[k] == ref) { dup = 1; break; }
            }
            if (!dup && seen_cnt < 64) {
                seen_mft[seen_cnt++] = ref;
                if (ref == mft_no) {
                    scan_record_for_attr(rec, v->mft_rec_size, want_type, require_unnamed, ar);
                } else if (read_mft_record(v, ref, ext_rec) == 0) {
                    scan_record_for_attr(ext_rec, v->mft_rec_size, want_type, require_unnamed, ar);
                }
            }
        }
        pos += elen;
    }
    free(ext_rec);
    free(al_bytes);
    free(rec);
    return ar->found ? 0 : -1;
}

/* Parse index entries from an NTFS Index Node header (inside $INDEX_ROOT or INDX block) */
typedef struct {
    NtfsRoDirEnt *out;
    int           max_entries;
    int           count;
    const char   *find_name;
    int           found;
    uint64_t      found_mft;
    int           found_is_dir;
    uint64_t      found_size;
} DirWalkCtx;

static void parse_index_node(const uint8_t *nh, uint32_t max_len, DirWalkCtx *ctx) {
    if (max_len < 16U) return;
    uint32_t eoff = rd_le32(nh + 0);
    uint32_t esz  = rd_le32(nh + 4);
    if (esz > max_len) esz = max_len;
    uint32_t pos = eoff;

    while (pos + 16U <= esz) {
        const uint8_t *e = nh + pos;
        uint64_t mft_ref = rd_le64(e + 0) & 0x0000FFFFFFFFFFFFULL;
        uint16_t elen    = rd_le16(e + 8);
        uint16_t klen    = rd_le16(e + 10);
        uint32_t flags   = rd_le32(e + 12);
        if (elen < 16U || pos + elen > esz) break;
        if (flags & 0x02U) break; /* LAST_ENTRY */

        if (klen >= 66U && pos + 16U + klen <= esz && mft_ref >= 24ULL) {
            const uint8_t *fn = e + 16;
            uint8_t nlen = fn[64];
            uint8_t nsp  = fn[65];
            /* Skip DOS-only 8.3 short aliases (namespace 2) */
            if (nsp != 2U && nlen > 0 && (uint32_t)66U + (uint32_t)nlen * 2U <= klen) {
                char nm[256];
                utf16le_to_utf8(fn + 66, nlen, nm, sizeof(nm));
                if (nm[0] && nm[0] != '$' && strcmp(nm, ".") != 0 && strcmp(nm, "..") != 0) {
                    uint64_t fflags = rd_le64(fn + 56);
                    int      is_dir = (fflags & 0x10000000ULL) ? 1 : 0;
                    uint64_t rsize  = is_dir ? 0ULL : rd_le64(fn + 48);

                    if (ctx->find_name) {
                        if (strcasecmp(nm, ctx->find_name) == 0) {
                            ctx->found        = 1;
                            ctx->found_mft    = mft_ref;
                            ctx->found_is_dir = is_dir;
                            ctx->found_size   = rsize;
                            return;
                        }
                    } else if (ctx->out && ctx->count < ctx->max_entries) {
                        /* Deduplicate identical names (e.g. hardlink/Win32+POSIX) */
                        int dup = 0;
                        for (int k = 0; k < ctx->count; k++) {
                            if (strcasecmp(ctx->out[k].name, nm) == 0) { dup = 1; break; }
                        }
                        if (!dup) {
                            strncpy(ctx->out[ctx->count].name, nm, sizeof(ctx->out[ctx->count].name) - 1);
                            ctx->out[ctx->count].name[sizeof(ctx->out[ctx->count].name) - 1] = '\0';
                            ctx->out[ctx->count].is_dir = is_dir;
                            ctx->out[ctx->count].size   = rsize;
                            ctx->count++;
                        }
                    }
                }
            }
        }
        pos += elen;
    }
}

static int walk_directory(const NtfsRoVol *v, uint64_t dir_mft, DirWalkCtx *ctx) {
    /* 1. $INDEX_ROOT (0x90) - resident */
    AttrResult ir;
    if (load_attr_full(v, dir_mft, 0x90U, 0, &ir) == 0) {
        if (ir.is_resident && ir.res_buf && ir.res_len > 16U) {
            parse_index_node(ir.res_buf + 16, ir.res_len - 16U, ctx);
        }
        attr_result_free(&ir);
        if (ctx->find_name && ctx->found) return 0;
    }

    /* 2. $INDEX_ALLOCATION (0xA0) - non-resident INDX blocks */
    AttrResult ia;
    if (load_attr_full(v, dir_mft, 0xA0U, 0, &ia) == 0) {
        if (ia.runs && ia.run_count > 0 && ia.real_size >= v->idx_blk_size) {
            uint32_t bsz = v->idx_blk_size;
            uint8_t *blk = (uint8_t *)malloc(bsz);
            if (blk) {
                uint64_t nblocks = ia.real_size / bsz;
                if (nblocks > 4096ULL) nblocks = 4096ULL;
                for (uint64_t bi = 0; bi < nblocks; bi++) {
                    if (read_from_runs(v, ia.runs, ia.run_count, bi * bsz, bsz, blk) != 0) break;
                    if (memcmp(blk, "INDX", 4) != 0) continue;
                    apply_usa_fixup(blk, bsz);
                    parse_index_node(blk + 24, bsz - 24U, ctx);
                    if (ctx->find_name && ctx->found) break;
                    if (!ctx->find_name && ctx->count >= ctx->max_entries) break;
                }
                free(blk);
            }
        }
        attr_result_free(&ia);
    }
    return 0;
}

static int parse_vol_and_rel(const char *path, int *vol_idx_out, const char **rel_out) {
    if (!path) return -1;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    if (strncasecmp(p, "ntfsro", 6) != 0 || p[6] < '0' || p[6] > '7' || p[7] != ':') return -1;
    int idx = p[6] - '0';
    if (idx < 0 || idx >= g_vol_count || !g_vols[idx].active) return -1;
    *vol_idx_out = idx;
    const char *rest = p + 8;
    while (*rest == '/') rest++;
    *rel_out = rest;
    return 0;
}

static int resolve_mft(const char *path, int *vol_idx_out, uint64_t *mft_out,
                       int *is_dir_out, uint64_t *size_out) {
    int vidx = -1;
    const char *rel = NULL;
    if (parse_vol_and_rel(path, &vidx, &rel) != 0) return -1;

    const NtfsRoVol *v = &g_vols[vidx];
    uint64_t cur_mft = 5ULL; /* Root directory is always MFT record 5 */
    int      cur_dir = 1;
    uint64_t cur_sz  = 0;

    while (*rel) {
        char comp[256];
        size_t clen = 0;
        while (*rel && *rel != '/' && clen + 1 < sizeof(comp)) {
            comp[clen++] = *rel++;
        }
        comp[clen] = '\0';
        while (*rel == '/') rel++;
        if (clen == 0) continue;
        if (!cur_dir) return -1;

        DirWalkCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.find_name = comp;
        walk_directory(v, cur_mft, &ctx);
        if (!ctx.found) return -1;

        cur_mft = ctx.found_mft;
        cur_dir = ctx.found_is_dir;
        cur_sz  = ctx.found_size;
    }

    if (!cur_dir && size_out) {
        /* Always read authoritative $DATA real_size for files (handles 4GB+ ISO/PKG accurately) */
        AttrResult da;
        if (load_attr_full(v, cur_mft, 0x80U, 1, &da) == 0) {
            cur_sz = da.real_size;
            attr_result_free(&da);
        }
    }

    if (vol_idx_out) *vol_idx_out = vidx;
    if (mft_out)     *mft_out     = cur_mft;
    if (is_dir_out)  *is_dir_out  = cur_dir;
    if (size_out)    *size_out    = cur_sz;
    return 0;
}

static int try_mount_partition(int port, uint64_t dev_id, uint32_t handle,
                               uint32_t dev_sec_sz, uint64_t part_lba) {
    if (g_vol_count >= MAX_NTFSRO_MOUNTS) return -1;
    uint8_t vbr[4096] __attribute__((aligned(16)));
    memset(vbr, 0, sizeof(vbr));
    if (raw_read_sectors(handle, dev_sec_sz, part_lba, 1, vbr) != 0) return -1;
    if (memcmp(vbr + 3, "NTFS    ", 8) != 0) return -1;

    uint32_t bps = rd_le16(vbr + 11);
    uint8_t  spc_raw = vbr[13];
    uint32_t spc = (spc_raw <= 128U) ? (uint32_t)spc_raw : (1U << (256U - (uint32_t)spc_raw));
    if (bps < 512U || bps > 4096U || spc == 0) return -1;

    int8_t mft_sz_raw = (int8_t)vbr[0x40];
    uint32_t mft_rec_sz = (mft_sz_raw < 0) ? (1U << (uint32_t)(-mft_sz_raw)) : ((uint32_t)mft_sz_raw * bps * spc);
    int8_t idx_sz_raw = (int8_t)vbr[0x44];
    uint32_t idx_blk_sz = (idx_sz_raw < 0) ? (1U << (uint32_t)(-idx_sz_raw)) : ((uint32_t)idx_sz_raw * bps * spc);
    if (mft_rec_sz < 512U || mft_rec_sz > 16384U) mft_rec_sz = 1024U;
    if (idx_blk_sz < 512U || idx_blk_sz > 65536U) idx_blk_sz = 4096U;

    NtfsRoVol *v = &g_vols[g_vol_count];
    memset(v, 0, sizeof(*v));
    v->active       = 1;
    v->port         = port;
    v->dev_id       = dev_id;
    v->handle       = handle;
    v->dev_sec_sz   = dev_sec_sz;
    v->max_xfer_sec = NTFSRO_MAX_XFER_BYTES / (dev_sec_sz ? dev_sec_sz : 512U);
    v->part_lba     = part_lba;
    v->bps          = bps;
    v->spc          = spc;
    v->cluster_size = bps * spc;
    v->mft_rec_size = mft_rec_sz;
    v->idx_blk_size = idx_blk_sz;
    v->total_bytes  = rd_le64(vbr + 0x28) * (uint64_t)bps;
    v->mft_lcn      = rd_le64(vbr + 0x30);
    snprintf(v->name, sizeof(v->name), "ntfsro%d", g_vol_count);

    /* Bootstrap MFT Record 0 ($MFT) to get full $MFT runlist */
    uint8_t *mft0 = (uint8_t *)malloc(v->mft_rec_size);
    if (!mft0) { v->active = 0; return -1; }
    if (read_mft_record(v, 0ULL, mft0) != 0) {
        free(mft0);
        v->active = 0;
        return -1;
    }
    AttrResult mft_data;
    memset(&mft_data, 0, sizeof(mft_data));
    scan_record_for_attr(mft0, v->mft_rec_size, 0x80U, 1, &mft_data);
    free(mft0);

    if (!mft_data.found || !mft_data.runs || mft_data.run_count <= 0) {
        attr_result_free(&mft_data);
        v->active = 0;
        return -1;
    }
    v->mft_runs      = mft_data.runs;
    v->mft_run_count = mft_data.run_count;
    mft_data.runs    = NULL;
    attr_result_free(&mft_data);

    g_vol_count++;
    return 0;
}

void ntfsro_unmount_all(void) {
    for (int i = 0; i < g_vol_count; i++) {
        if (g_vols[i].active) {
#ifdef __lv2ppu__
            ro_lv2_close(g_vols[i].handle);
#endif
            free(g_vols[i].mft_runs);
            memset(&g_vols[i], 0, sizeof(g_vols[i]));
        }
    }
    g_vol_count = 0;
}

int ntfsro_unmount_one(const char *mount_name) {
    if (!mount_name || g_vol_count <= 0) return -1;
    char target[32];
    const char *p = (mount_name[0] == '/') ? (mount_name + 1) : mount_name;
    size_t j = 0;
    while (p[j] && p[j] != ':' && p[j] != '/' && j + 1 < sizeof(target)) {
        target[j] = p[j];
        j++;
    }
    target[j] = '\0';

    for (int i = 0; i < g_vol_count; i++) {
        if (g_vols[i].active && strcasecmp(g_vols[i].name, target) == 0) {
#ifdef __lv2ppu__
            ro_lv2_close(g_vols[i].handle);
#endif
            free(g_vols[i].mft_runs);
            for (int k = i; k + 1 < g_vol_count; k++) {
                g_vols[k] = g_vols[k + 1];
                snprintf(g_vols[k].name, sizeof(g_vols[k].name), "ntfsro%d", k);
            }
            g_vol_count--;
            memset(&g_vols[g_vol_count], 0, sizeof(g_vols[g_vol_count]));
            return 0;
        }
    }
    return -1;
}

int ntfsro_mount_all(void) {
#ifdef __lv2ppu__
    ntfsro_unmount_all();
    /* Jika libntfs_ext sudah berhasil mount semua, lewati agar tidak bentrok handle */
    if (fs_get_ntfs_count() > 0) return 0;

    uint8_t devinfo[128] __attribute__((aligned(16)));
    uint8_t sec0[4096]   __attribute__((aligned(16)));

    for (int port = 0; port < MAX_NTFSRO_MOUNTS && g_vol_count < MAX_NTFSRO_MOUNTS; port++) {
        /* Lewati port yang sudah di-mount native FAT32 (/dev_usb00x) */
        char fat_p[24];
        snprintf(fat_p, sizeof(fat_p), "/dev_usb00%d", port);
        sysFSStat fst;
        if (sysLv2FsStat(fat_p, &fst) == 0) continue;

        uint64_t dev_id = ntfsro_usb_dev_id(port);
        memset(devinfo, 0, sizeof(devinfo));
        if (ro_lv2_info(dev_id, devinfo) != 0) continue;

        uint32_t sec_sz = 512U;
        memcpy(&sec_sz, devinfo + 0x30, 4);
        if (sec_sz < 512U || sec_sz > 4096U || (sec_sz & (sec_sz - 1U)) != 0) sec_sz = 512U;

        u32 h = 0;
        if (ro_lv2_open(dev_id, &h) != 0) continue;

        memset(sec0, 0, sizeof(sec0));
        if (raw_read_sectors(h, sec_sz, 0ULL, 1U, sec0) != 0) {
            ro_lv2_close(h);
            continue;
        }

        int mounted = 0;
        if (sec0[510] == 0x55 && sec0[511] == 0xAA) {
            /* Cek apakah GPT (tipe 0xEE) */
            int is_gpt = 0;
            for (int e = 0; e < 4; e++) {
                if (sec0[446 + e * 16 + 4] == 0xEE) { is_gpt = 1; break; }
            }
            if (is_gpt) {
                uint8_t gpth[4096] __attribute__((aligned(16)));
                if (raw_read_sectors(h, sec_sz, 1ULL, 1U, gpth) == 0 && memcmp(gpth, "EFI PART", 8) == 0) {
                    uint64_t pe_lba = rd_le64(gpth + 72);
                    uint32_t pe_cnt = rd_le32(gpth + 80);
                    uint32_t pe_sz  = rd_le32(gpth + 84);
                    if (pe_cnt > 16U) pe_cnt = 16U;
                    if (pe_sz >= 128U && pe_sz <= 512U) {
                        uint8_t pebuf[4096] __attribute__((aligned(16)));
                        if (raw_read_sectors(h, sec_sz, pe_lba, (pe_cnt * pe_sz + sec_sz - 1U) / sec_sz, pebuf) == 0) {
                            for (uint32_t i = 0; i < pe_cnt; i++) {
                                const uint8_t *pe = pebuf + i * pe_sz;
                                uint64_t flba = rd_le64(pe + 32);
                                if (flba == 0) continue;
                                if (try_mount_partition(port, dev_id, h, sec_sz, flba) == 0) {
                                    mounted = 1;
                                    break;
                                }
                            }
                        }
                    }
                }
            } else {
                /* MBR standar: cek semua 4 entri partisi */
                for (int e = 0; e < 4; e++) {
                    const uint8_t *pe = sec0 + 446 + e * 16;
                    uint8_t  pt   = pe[4];
                    uint32_t flba = rd_le32(pe + 8);
                    if (pt == 0x07 && flba > 0) {
                        if (try_mount_partition(port, dev_id, h, sec_sz, (uint64_t)flba) == 0) {
                            mounted = 1;
                            break;
                        }
                    }
                }
            }
        } else if (memcmp(sec0 + 3, "NTFS    ", 8) == 0) {
            /* Superfloppy NTFS tanpa MBR */
            if (try_mount_partition(port, dev_id, h, sec_sz, 0ULL) == 0) {
                mounted = 1;
            }
        }

        if (!mounted) {
            ro_lv2_close(h);
        }
    }
    return g_vol_count;
#else
    return 0;
#endif
}

int ntfsro_get_count(void) { return g_vol_count; }

const char *ntfsro_get_name(int index) {
    if (index >= 0 && index < g_vol_count && g_vols[index].active) return g_vols[index].name;
    return NULL;
}

int ntfsro_is_path(const char *path) {
    if (!path) return 0;
    const char *p = (path[0] == '/') ? (path + 1) : path;
    return (strncasecmp(p, "ntfsro", 6) == 0 && p[6] >= '0' && p[6] <= '7' && p[7] == ':') ? 1 : 0;
}

int ntfsro_stat(const char *path, int *is_dir_out, uint64_t *size_out) {
    return resolve_mft(path, NULL, NULL, is_dir_out, size_out);
}

int ntfsro_list_dir(const char *path, NtfsRoDirEnt *out, int max_entries) {
    int vidx = -1, is_dir = 0;
    uint64_t mft_no = 0;
    if (resolve_mft(path, &vidx, &mft_no, &is_dir, NULL) != 0 || !is_dir) return 0;

    DirWalkCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.out         = out;
    ctx.max_entries = max_entries;
    walk_directory(&g_vols[vidx], mft_no, &ctx);
    return ctx.count;
}

int ntfsro_get_space(const char *path, uint64_t *total_out, uint64_t *free_out) {
    int vidx = -1;
    const char *rel = NULL;
    if (parse_vol_and_rel(path, &vidx, &rel) != 0) return -1;
    if (total_out) *total_out = g_vols[vidx].total_bytes;
    if (free_out)  *free_out  = 0ULL; /* Read-Only */
    return 0;
}

NtfsRoFile *ntfsro_open(const char *path) {
    int vidx = -1, is_dir = 0;
    uint64_t mft_no = 0;
    if (resolve_mft(path, &vidx, &mft_no, &is_dir, NULL) != 0 || is_dir) return NULL;

    const NtfsRoVol *v = &g_vols[vidx];
    AttrResult da;
    if (load_attr_full(v, mft_no, 0x80U, 1, &da) != 0) return NULL;

    NtfsRoFile *f = (NtfsRoFile *)calloc(1, sizeof(NtfsRoFile));
    if (!f) { attr_result_free(&da); return NULL; }

    f->vol_idx     = vidx;
    f->is_resident = da.is_resident;
    f->file_size   = da.real_size;
    f->pos         = 0;
    if (da.is_resident) {
        f->res_data = da.res_buf;
        da.res_buf  = NULL;
    } else {
        f->runs      = da.runs;
        f->run_count = da.run_count;
        da.runs      = NULL;
        f->cache_buf = (uint8_t *)memalign(64, NTFSRO_CACHE_SIZE);
        if (!f->cache_buf) f->cache_buf = (uint8_t *)malloc(NTFSRO_CACHE_SIZE);
    }
    attr_result_free(&da);
    return f;
}

int ntfsro_seek(NtfsRoFile *f, uint64_t offset) {
    if (!f) return -1;
    if (offset > f->file_size) offset = f->file_size;
    f->pos = offset;
    return 0;
}

int64_t ntfsro_read(NtfsRoFile *f, void *buf, size_t len) {
    if (!f || !buf || len == 0) return 0;
    if (f->pos >= f->file_size) return 0;
    uint64_t rem = f->file_size - f->pos;
    if ((uint64_t)len > rem) len = (size_t)rem;

    if (f->is_resident) {
        if (f->res_data) memcpy(buf, f->res_data + f->pos, len);
        else memset(buf, 0, len);
        f->pos += len;
        return (int64_t)len;
    }

    const NtfsRoVol *v = &g_vols[f->vol_idx];
    uint8_t *dst = (uint8_t *)buf;
    size_t done = 0;

    while (done < len) {
        /* Serve from 64 KB read-ahead cache if hit */
        if (f->cache_buf && f->cache_len > 0 &&
            f->pos >= f->cache_off && f->pos < f->cache_off + f->cache_len) {
            uint32_t coff  = (uint32_t)(f->pos - f->cache_off);
            uint32_t avail = f->cache_len - coff;
            size_t   take  = len - done;
            if (take > avail) take = avail;
            memcpy(dst + done, f->cache_buf + coff, take);
            f->pos += take;
            done   += take;
            continue;
        }

        /* Large aligned read (>= 64 KB): read directly into dst without double copy */
        if (len - done >= NTFSRO_CACHE_SIZE) {
            uint32_t chunk = (len - done > 4096U * 1024U) ? (4096U * 1024U) : (uint32_t)(len - done);
            if (read_from_runs(v, f->runs, f->run_count, f->pos, chunk, dst + done) != 0) {
                return (done > 0) ? (int64_t)done : -1;
            }
            f->pos += chunk;
            done   += chunk;
        } else if (f->cache_buf) {
            /* Refill 64 KB cache */
            uint64_t f_rem = f->file_size - f->pos;
            uint32_t fill  = (f_rem > NTFSRO_CACHE_SIZE) ? NTFSRO_CACHE_SIZE : (uint32_t)f_rem;
            if (read_from_runs(v, f->runs, f->run_count, f->pos, fill, f->cache_buf) != 0) {
                return (done > 0) ? (int64_t)done : -1;
            }
            f->cache_off = f->pos;
            f->cache_len = fill;
        } else {
            uint32_t chunk = (uint32_t)(len - done);
            if (read_from_runs(v, f->runs, f->run_count, f->pos, chunk, dst + done) != 0) {
                return (done > 0) ? (int64_t)done : -1;
            }
            f->pos += chunk;
            done   += chunk;
        }
    }
    return (int64_t)done;
}

void ntfsro_close(NtfsRoFile *f) {
    if (!f) return;
    free(f->res_data);
    free(f->runs);
    free(f->cache_buf);
    free(f);
}
