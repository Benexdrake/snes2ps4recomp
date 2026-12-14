/* The console's libc compares byte by byte; the framework checks guest code
 * against the original image with memcmp on many dispatches (title screen:
 * a third of the frame). Hooked with ld --wrap. */
#include <stddef.h>
#include <emmintrin.h>

int __wrap_memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;
    while (n >= 64) {
        __m128i e = _mm_and_si128(
            _mm_and_si128(
                _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)p), _mm_loadu_si128((const __m128i *)q)),
                _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 16)), _mm_loadu_si128((const __m128i *)(q + 16)))),
            _mm_and_si128(
                _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 32)), _mm_loadu_si128((const __m128i *)(q + 32))),
                _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(p + 48)), _mm_loadu_si128((const __m128i *)(q + 48)))));
        if (_mm_movemask_epi8(e) != 0xFFFF) break;
        p += 64; q += 64; n -= 64;
    }
    while (n >= 16) {
        unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(
            _mm_loadu_si128((const __m128i *)p), _mm_loadu_si128((const __m128i *)q)));
        if (m != 0xFFFF) {
            unsigned i = (unsigned)__builtin_ctz(~m);
            return p[i] - q[i];
        }
        p += 16; q += 16; n -= 16;
    }
    for (; n; n--, p++, q++)
        if (*p != *q) return *p - *q;
    return 0;
}
