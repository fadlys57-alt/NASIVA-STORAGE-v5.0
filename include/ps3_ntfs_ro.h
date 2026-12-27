/* =========================================================================
 * Native Read-Only NTFS Driver untuk PS3 (LV2 sys_storage, MBR & GPT)
 * Fallback otomatis ala mmCM PFS Driver saat libntfs_ext gagal mount (EIO).
 * ========================================================================= */
#ifndef PS3_NTFS_RO_H
#define PS3_NTFS_RO_H

#include <stdint.h>
#include <stddef.h>

#define MAX_NTFSRO_MOUNTS 8

typedef struct {
    char     name[256];
    int      is_dir;
    uint64_t size;
} NtfsRoDirEnt;

typedef struct NtfsRoFile NtfsRoFile;

int         ntfsro_mount_all(void);
void        ntfsro_unmount_all(void);
int         ntfsro_unmount_one(const char *mount_name);
int         ntfsro_get_count(void);
const char *ntfsro_get_name(int index);
int         ntfsro_is_path(const char *path);

int         ntfsro_stat(const char *path, int *is_dir_out, uint64_t *size_out);
int         ntfsro_list_dir(const char *path, NtfsRoDirEnt *out, int max_entries);
int         ntfsro_get_space(const char *path, uint64_t *total_out, uint64_t *free_out);

NtfsRoFile *ntfsro_open(const char *path);
int64_t     ntfsro_read(NtfsRoFile *f, void *buf, size_t len);
int         ntfsro_seek(NtfsRoFile *f, uint64_t offset);
void        ntfsro_close(NtfsRoFile *f);

#endif /* PS3_NTFS_RO_H */
