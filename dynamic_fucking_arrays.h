#ifndef MY_HEADER_H
#define MY_HEADER_H

#include <stddef.h>

typedef struct {
    void  *items;
    size_t item_size;
    size_t len;
    size_t capacity;
} Array;

#define DA_APPEND(da, item) do {                                                        \
    typeof(item) _tmp = (item);                                                         \
    if ((da)->item_size == 0) (da)->item_size = sizeof(_tmp);                           \
    if ((da)->len >= (da)->capacity) {                                                  \
        (da)->capacity = (da)->capacity == 0 ? 256 : (da)->capacity * 2;               \
        (da)->items    = realloc((da)->items, (da)->capacity * (da)->item_size);        \
    }                                                                                   \
    memcpy((char *)(da)->items + (da)->len * (da)->item_size, &_tmp, (da)->item_size);  \
    (da)->len++;                                                                        \
} while (0)

#define DA_GET(da, T, i)   (*(T *)((char *)(da)->items + (i) * (da)->item_size))
#define DA_GETP(da, T, i)  ((T *)((char *)(da)->items + (i) * (da)->item_size))
#define DA_FREE(da)        do { free((da)->items); *(da) = (Array){0}; } while (0)

#endif
