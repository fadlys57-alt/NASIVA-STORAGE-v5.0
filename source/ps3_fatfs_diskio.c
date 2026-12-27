/* =========================================================================
 * PS3 LV2 sys_storage Disk I/O Backend untuk ChaN FatFs (exFAT + GPT 64-bit)
 * ========================================================================= */
#include <stdint.h>
#include <string.h>
#include <time.h>

#ifdef USE_EXFAT
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

#ifdef __lv2ppu__
#include <ppu-lv2.h>
#endif

#define PS3_FF_MAX_DRIVES 8
#define PS3_FF_MAX_XFER_SECTORS 256U /* 128 KB per LV2 sys_storage call */

typedef struct {
    int      attached;
    uint64_t dev_id;
    uint32_t handle;
    uint64_t sector_count;
    uint32_t sector_size;
} Ps3FatFsDrive;

static Ps3FatFsDrive g_ff_drv[PS3_FF_MAX_DRIVES];

#ifdef __lv2ppu__
static s32 ff_lv2_storage_open(u64 dev, u32 *handle) {
    lv2syscall4(600, dev, 0, (u64)handle, 0);
    return_to_user_prog(s32);
}

static s32 ff_lv2_storage_close(u32 handle) {
    lv2syscall1(601, handle);
    return_to_user_prog(s32);
}

static s32 ff_lv2_storage_read(u32 handle, u64 start_sector, u32 sectors, void *buf, u32 *nread) {
    lv2syscall7(602, handle, 0, start_sector, sectors, (u64)buf, (u64)nread, 0);
    return_to_user_prog(s32);
}

static s32 ff_lv2_storage_write(u32 handle, u64 start_sector, u32 sectors, const void *buf, u32 *nwritten) {
    lv2syscall7(603, handle, 0, start_sector, sectors, (u64)buf, (u64)nwritten, 0);
    return_to_user_prog(s32);
}

static s32 ff_lv2_storage_get_info(u64 dev, void *info) {
    lv2syscall2(609, dev, (u64)info);
    return_to_user_prog(s32);
}
#endif

int fflib_init(void) {
    memset(g_ff_drv, 0, sizeof(g_ff_drv));
    return FR_OK;
}

int fflib_detach(int id) {
    if (id < 0 || id >= PS3_FF_MAX_DRIVES) return FR_INVALID_DRIVE;
    if (g_ff_drv[id].attached) {
#ifdef __lv2ppu__
        ff_lv2_storage_close(g_ff_drv[id].handle);
#endif
        memset(&g_ff_drv[id], 0, sizeof(g_ff_drv[id]));
    }
    return FR_OK;
}

int fflib_attach(int id, uint64_t dev_id, int nowait) {
    (void)nowait;
    if (id < 0 || id >= PS3_FF_MAX_DRIVES) return FR_INVALID_DRIVE;
    fflib_detach(id);

#ifdef __lv2ppu__
    u32 h = 0;
    if (ff_lv2_storage_open(dev_id, &h) != 0) {
        return FR_NOT_READY;
    }

    uint64_t sectors = 0;
    uint32_t sec_sz  = 512;
    uint8_t devinfo[128] __attribute__((aligned(16)));
    memset(devinfo, 0, sizeof(devinfo));
    if (ff_lv2_storage_get_info(dev_id, devinfo) == 0) {
        memcpy(&sectors, devinfo + 0x28, 8);
        memcpy(&sec_sz,  devinfo + 0x30, 4);
    }
    if (sec_sz == 0 || (sec_sz & (sec_sz - 1)) != 0 || sec_sz > 4096) sec_sz = 512;

    g_ff_drv[id].attached     = 1;
    g_ff_drv[id].dev_id       = dev_id;
    g_ff_drv[id].handle       = h;
    g_ff_drv[id].sector_count = sectors;
    g_ff_drv[id].sector_size  = sec_sz;
    return FR_OK;
#else
    (void)dev_id;
    return FR_NOT_READY;
#endif
}

DSTATUS disk_status(BYTE pdrv) {
    if (pdrv >= PS3_FF_MAX_DRIVES || !g_ff_drv[pdrv].attached) return STA_NOINIT | STA_NODISK;
    return 0;
}

DSTATUS disk_initialize(BYTE pdrv) {
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv >= PS3_FF_MAX_DRIVES || !g_ff_drv[pdrv].attached) return RES_NOTRDY;
    if (!buff || count == 0) return RES_PARERR;
#ifdef __lv2ppu__
    Ps3FatFsDrive *d = &g_ff_drv[pdrv];
    UINT done = 0;
    while (done < count) {
        UINT chunk = count - done;
        if (chunk > PS3_FF_MAX_XFER_SECTORS) chunk = PS3_FF_MAX_XFER_SECTORS;
        u32 nr = 0;
        s32 rc = ff_lv2_storage_read(d->handle, (u64)sector + (u64)done, (u32)chunk,
                                     buff + ((size_t)done * (size_t)d->sector_size), &nr);
        if (rc != 0 || nr == 0) return RES_ERROR;
        done += (UINT)nr;
    }
    return RES_OK;
#else
    (void)sector;
    return RES_ERROR;
#endif
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv >= PS3_FF_MAX_DRIVES || !g_ff_drv[pdrv].attached) return RES_NOTRDY;
    if (!buff || count == 0) return RES_PARERR;
#ifdef __lv2ppu__
    Ps3FatFsDrive *d = &g_ff_drv[pdrv];
    UINT done = 0;
    while (done < count) {
        UINT chunk = count - done;
        if (chunk > PS3_FF_MAX_XFER_SECTORS) chunk = PS3_FF_MAX_XFER_SECTORS;
        u32 nw = 0;
        s32 rc = ff_lv2_storage_write(d->handle, (u64)sector + (u64)done, (u32)chunk,
                                      buff + ((size_t)done * (size_t)d->sector_size), &nw);
        if (rc != 0 || nw == 0) return RES_ERROR;
        done += (UINT)nw;
    }
    return RES_OK;
#else
    (void)sector;
    return RES_ERROR;
#endif
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (pdrv >= PS3_FF_MAX_DRIVES || !g_ff_drv[pdrv].attached) return RES_NOTRDY;
    Ps3FatFsDrive *d = &g_ff_drv[pdrv];
    switch (cmd) {
        case CTRL_SYNC:
            return RES_OK;
        case GET_SECTOR_COUNT:
            if (!buff) return RES_PARERR;
            *(LBA_t *)buff = (LBA_t)d->sector_count;
            return RES_OK;
        case GET_SECTOR_SIZE:
            if (!buff) return RES_PARERR;
            *(WORD *)buff = (WORD)d->sector_size;
            return RES_OK;
        case GET_BLOCK_SIZE:
            if (!buff) return RES_PARERR;
            *(DWORD *)buff = 1;
            return RES_OK;
        default:
            return RES_PARERR;
    }
}

DWORD get_fattime(void) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    if (!t || t->tm_year < 80) return ((DWORD)(2026 - 1980) << 25) | ((DWORD)1 << 21) | ((DWORD)1 << 16);
    return ((DWORD)(t->tm_year - 80) << 25) |
           ((DWORD)(t->tm_mon + 1) << 21)   |
           ((DWORD)t->tm_mday << 16)        |
           ((DWORD)t->tm_hour << 11)        |
           ((DWORD)t->tm_min << 5)          |
           ((DWORD)(t->tm_sec >> 1));
}
#endif /* USE_EXFAT */
