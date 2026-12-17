/* Extracted comparator and setter with host mocks, not kernel or disk I/O. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

typedef uint8_t __u8;
typedef int BOOL;
#define TRUE 1
struct rb_node { int unused; };
struct ext4_xattr_item {
    int is_data;
    int name_index;
    const char *name;
    size_t name_len;
    void *data;
    size_t data_size;
    struct rb_node node;
};
struct fs { size_t BlockSize; };
struct ext4_xattr_ref { struct fs *fs; int dirty; };
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))

static int bad_memory_call;
static int checked_memcmp(const void *a, const void *b, size_t n)
{
    if (!a || !b) { bad_memory_call = 1; return 0; }
    return memcmp(a, b, n);
}
static void *checked_memcpy(void *a, const void *b, size_t n)
{
    if (!a || !b) { bad_memory_call = 1; return a; }
    return memcpy(a, b, n);
}
static struct ext4_xattr_item stored;
static struct ext4_xattr_item *ext4_xattr_lookup_item(struct ext4_xattr_ref *ref,
    __u8 index, const char *name, size_t len)
{ (void)ref; (void)index; (void)name; (void)len; return &stored; }
static int ext4_xattr_resize_item(struct ext4_xattr_ref *ref,
    struct ext4_xattr_item *item, size_t size)
{ (void)ref; item->data_size = size; return 0; }
static struct ext4_xattr_item *ext4_xattr_insert_item(struct ext4_xattr_ref *ref,
    __u8 index, const char *name, size_t len, const void *data, size_t size, int *err)
{ (void)ref; (void)index; (void)name; (void)len; (void)data; (void)size; *err = 0; return &stored; }
#define memcmp checked_memcmp
#define memcpy checked_memcpy
#include "xattr_empty_under_test.inc"
#undef memcmp
#undef memcpy

int main(void)
{
    char storage[4] = {0};
    struct fs fs = {1024};
    struct ext4_xattr_ref ref = {&fs, 0};
    struct ext4_xattr_item a = {0, 2, NULL, 0, NULL, 0, {0}};
    struct ext4_xattr_item b = {0, 2, NULL, 0, NULL, 0, {0}};
    stored.data = storage;
    stored.data_size = 0;
    if (ext4_xattr_item_cmp(&a.node, &b.node) != 0 || bad_memory_call)
        return 1;
    if (ext4_fs_set_xattr(&ref, 2, NULL, 0, NULL, 0, 1) ||
        !ref.dirty || bad_memory_call)
        return 1;
    a.name = "a"; b.name = "b"; a.name_len = b.name_len = 1;
    if (ext4_xattr_item_cmp(&a.node, &b.node) >= 0 || bad_memory_call)
        return 1;
    ref.dirty = 0;
    if (ext4_fs_set_xattr(&ref, 2, NULL, 0, "xy", 2, 1) ||
        !ref.dirty || memcmp(storage, "xy", 2) || bad_memory_call)
        return 1;
    puts("PASS: empty xattr names and values avoid null C library arguments");
    return 0;
}
