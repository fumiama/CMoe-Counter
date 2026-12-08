#ifndef COUNTER_H
#define COUNTER_H

#include <errno.h>
#include <inttypes.h>
#include <simple_protobuf.h>
#include <string.h>

#define COUNTER_NAME_LEN 64
typedef struct counter_t {
    char name[COUNTER_NAME_LEN];
    uint32_t count;
} counter_t;

static inline simple_pb_lock_t *open_counter(const char *path, int create) {
    const uint32_t fields[] = {sizeof(((counter_t *)0)->name), sizeof(uint32_t)};
    simple_pb_lock_t *tx = open_pb_lock(path, create, fields, sizeof(counter_t));
    if (!tx) return NULL;
    uintmax_t offset = 0;
    for (size_t i = 0; i < count_pb_lock(tx); ++i) {
        const simple_pb_t *pb = get_pb_lock(tx, i);
        counter_t item;
        memcpy(&item, pb->target, sizeof(item));
        size_t len = 0;
        while (len < sizeof(item.name) && item.name[len]) ++len;
        int invalid = !len || len == sizeof(item.name);
        for (size_t j = len + 1; j < sizeof(item.name); ++j)
            if (item.name[j]) invalid = 1;
        if (invalid) {
            close_pb_lock(tx);
            fprintf(stderr, "Invalid counter data at byte %" PRIuMAX " in %s.\n",
                    offset, path);
            errno = EINVAL;
            return NULL;
        }
        offset += pb->real_len;
    }
    return tx;
}

static inline counter_t get_counter(const simple_pb_lock_t *tx, size_t index) {
    counter_t item;
    memcpy(&item, get_pb_lock(tx, index)->target, sizeof(item));
    return item;
}

#endif
