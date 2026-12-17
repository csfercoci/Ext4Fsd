/* Test the actual driver group-length helper against a per-block oracle. */
#include <stdio.h>

typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
#include "group_geometry_under_test.inc"

int main(void)
{
    ULONG first, per_group, data_blocks, group;
    unsigned long cases = 0;
    for (first = 0; first <= 1; ++first) {
        for (per_group = 1; per_group <= 64; ++per_group) {
            for (data_blocks = 1; data_blocks <= 257; ++data_blocks) {
                ULONG groups = (data_blocks + per_group - 1) / per_group;
                ULONGLONG total = (ULONGLONG)first + data_blocks;
                for (group = 0; group < groups; ++group) {
                    ULONG bit, expected = 0, actual;
                    for (bit = 0; bit < per_group; ++bit) {
                        ULONGLONG block = (ULONGLONG)first +
                                          (ULONGLONG)group * per_group + bit;
                        if (block < total) ++expected;
                    }
                    actual = Ext2GroupBlockCount(total, first, per_group, group, groups);
                    if (actual != expected) {
                        fprintf(stderr, "FAIL first=%lu bpg=%lu data=%lu group=%lu: got=%lu expected=%lu\n",
                                first, per_group, data_blocks, group, actual, expected);
                        return 1;
                    }
                    ++cases;
                }
                if (Ext2GroupBlockCount(total, first, per_group, groups, groups) != 0)
                    return 1;
            }
        }
    }
    if (Ext2GroupBlockCount(100, 1, 0, 0, 1) != 0 ||
        Ext2GroupBlockCount(1, 1, 8, 0, 1) != 0 ||
        Ext2GroupBlockCount(10, 1, 8, 2, 3) != 0 ||
        Ext2GroupBlockCount(0x100000010ULL, 1, 0x80000000UL, 2, 3) != 15) {
        fputs("FAIL: invalid or 64-bit geometry\n", stderr);
        return 1;
    }
    printf("PASS: %lu group geometries and boundary checks\n", cases);
    return 0;
}
