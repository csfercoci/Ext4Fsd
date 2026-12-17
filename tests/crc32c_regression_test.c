/* Host test of the extracted production CRC32C implementation. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <intrin.h>
#include <nmmintrin.h>

typedef uint8_t __u8;
typedef uint32_t __u32;

#include "crc32c_under_test.inc"

static uint32_t reference_crc32c(uint32_t crc, const unsigned char *data,
                                 unsigned int length)
{
    unsigned int i;
    while (length--) {
        crc ^= *data++;
        for (i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0x82f63b78u & (0u - (crc & 1u)));
    }
    return crc;
}

static int run_vectors(void)
{
    static const unsigned char check[] = "123456789";
    unsigned char data[272];
    unsigned int seed, start, length, i;

    if (crc32c(0xffffffffu, check, 9) != 0x1cf96d7cu) {
        fputs("FAIL: standard CRC32C vector\n", stderr);
        return 1;
    }
    for (i = 0; i < sizeof(data); ++i)
        data[i] = (unsigned char)(i * 37u + 19u);
    for (seed = 0; seed < 4; ++seed) {
        uint32_t initial = seed == 0 ? 0u : seed == 1 ? 0xffffffffu :
                           seed == 2 ? 0x12345678u : 0xdeadbeefu;
        for (start = 0; start < 8; ++start) {
            for (length = 0; length <= 256; ++length) {
                uint32_t expected = reference_crc32c(initial, data + start, length);
                uint32_t actual = crc32c(initial, data + start, length);
                unsigned int split = length / 2;
                uint32_t partial = crc32c(initial, data + start, split);
                partial = crc32c(partial, data + start + split, length - split);
                if (actual != expected || partial != expected) {
                    fprintf(stderr, "FAIL: seed=%x offset=%u length=%u\n",
                            initial, start, length);
                    return 1;
                }
            }
        }
    }
    return 0;
}

int main(void)
{
#if defined(_M_AMD64) || defined(_M_X64)
    int hardware_available = production_has_sse42();

    /* Force the branch in the extracted algorithm, but never execute SSE4.2
     * on an unsupported CPU. The detection routine itself is unmodified. */
    forced_sse42 = 0;
    if (run_vectors())
        return 1;
    if (hardware_available) {
        forced_sse42 = 1;
        if (run_vectors())
            return 1;
    }
    puts(hardware_available ?
         "PASS: CRC32C table and SSE4.2 vector, alignment, seeds and incremental calculation" :
         "PASS: CRC32C table vector, alignment, seeds and incremental calculation (SSE4.2 unavailable)");
#else
    if (run_vectors())
        return 1;
    puts("PASS: CRC32C table vector, alignment, seeds and incremental calculation");
#endif
    return 0;
}
