#ifndef PAPER_BYTES_TARGET_H
#define PAPER_BYTES_TARGET_H

#include <float.h>

_Static_assert(FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128 && sizeof(float) == 4 &&
               DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && sizeof(double) == 8,
               "std:bytes requires IEEE binary32 and binary64");

static inline PaperSequence *P_bytes_alloc(uint64_t size, PaperDomain *home, P_site site) {
    // All memory managers return zeroed buffers, including newly reserved tiered storage.
    return P_text_new(size, home, site);
}

static inline PaperSequence *P_bytes_slice(PaperSequence *source, uint64_t start, uint64_t end,
                                         PaperDomain *home, P_site site) {
    if (start > end || end > source->length) P_panic(site, "byte buffer slice bounds are out of range");
    P_text_export(source, home, site);
    return P_text_range(source, start, end, home, site);
}

static inline void P_bytes_check(PaperSequence *buffer, uint64_t offset, size_t width, P_site site) {
    if (offset > buffer->length || width > buffer->length - offset) {
        P_panic(site, "byte buffer access is out of bounds");
    }
}

static inline uint64_t P_bytes_read_bits(PaperSequence *buffer, uint64_t offset, size_t width,
                                         bool big_endian, P_site site) {
    unsigned char data[8];
    P_bytes_check(buffer, offset, width, site);
    paper_buffer_read(buffer->buffer, paper_domain_of(buffer), offset, data, width, P_location(site));
    uint64_t value = 0;
    for (size_t i = 0; i < width; i++) {
        size_t index = big_endian ? i : width - 1 - i;
        value = (value << 8) | data[index];
    }
    return value;
}

static inline void P_bytes_write_bits(PaperSequence *buffer, uint64_t offset, uint64_t value, size_t width,
                                     bool big_endian, P_site site) {
    unsigned char data[8];
    P_bytes_check(buffer, offset, width, site);
    for (size_t i = 0; i < width; i++) {
        size_t index = big_endian ? width - 1 - i : i;
        data[index] = (unsigned char)value;
        value >>= 8;
    }
    paper_buffer_write(buffer->buffer, paper_domain_of(buffer), offset, data, width, P_location(site));
}

#define P_BYTES_NUMBER(Name, Type, Bits) \
    static inline Type P_bytes_read##Name(PaperSequence *buffer, uint64_t offset, bool big_endian, P_site site) { \
        Bits bits = (Bits)P_bytes_read_bits(buffer, offset, sizeof(Bits), big_endian, site); \
        Type value; \
        memcpy(&value, &bits, sizeof(value)); \
        return value; \
    } \
    static inline void P_bytes_write##Name(PaperSequence *buffer, uint64_t offset, Type value, \
                                          bool big_endian, P_site site) { \
        Bits bits; \
        memcpy(&bits, &value, sizeof(bits)); \
        P_bytes_write_bits(buffer, offset, bits, sizeof(bits), big_endian, site); \
    }

P_BYTES_NUMBER(U8, uint8_t, uint8_t)
P_BYTES_NUMBER(I8, int8_t, uint8_t)
P_BYTES_NUMBER(U16, uint16_t, uint16_t)
P_BYTES_NUMBER(I16, int16_t, uint16_t)
P_BYTES_NUMBER(U32, uint32_t, uint32_t)
P_BYTES_NUMBER(I32, int32_t, uint32_t)
P_BYTES_NUMBER(U64, uint64_t, uint64_t)
P_BYTES_NUMBER(I64, int64_t, uint64_t)
P_BYTES_NUMBER(F32, float, uint32_t)
P_BYTES_NUMBER(F64, double, uint64_t)

#undef P_BYTES_NUMBER

#endif
