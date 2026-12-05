#ifndef _APOLLO_COMPAT_H_
#define _APOLLO_COMPAT_H_

#include <stdint.h>
#include <stddef.h>

#define SUCCESS 0
#define FAILED  -1
#define APOLLO_DATA_PATH "/dev_hdd0/game/NASIVA001/USRDIR/"

typedef struct list_node_s {
    void *value;
    struct list_node_s *next;
} list_node_t;

typedef struct {
    list_node_t *head;
    list_node_t *tail;
    uint32_t     count;
} list_t;

list_t      *list_alloc(void);
void         list_free(list_t *list);
list_node_t *list_append(list_t *list, void *value);
list_node_t *list_head(list_t *list);
list_node_t *list_tail(list_t *list);
list_node_t *list_next(list_node_t *node);
void        *list_get(list_node_t *node);
uint32_t     list_count(list_t *list);

uint8_t     *x_to_u8_buffer(const char *hex);
int          wildcard_match(const char *data, const char *mask);
int          wildcard_match_icase(const char *data, const char *mask);
int          read_buffer(const char *file_path, uint8_t **buf, size_t *size);
int          write_buffer(const char *file_path, uint8_t *buf, size_t size);

#endif
