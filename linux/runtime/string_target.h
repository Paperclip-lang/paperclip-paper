#ifndef PAPER_STRING_TARGET_H
#define PAPER_STRING_TARGET_H

#include <stdarg.h>

#ifdef P_MEMORY_DOMAINS
typedef PaperDomain *P_text_home;
#else
typedef void *P_text_home;
#endif

static inline uint64_t P_text_length(P_string text) {
#ifdef P_MEMORY_DOMAINS
    return text->length;
#else
    return text.length;
#endif
}

static inline void P_text_export(P_string text, P_text_home home, P_site site) {
#ifdef P_MEMORY_DOMAINS
    paper_domain_export(text, home, P_location(site));
#else
    (void)text;
    (void)home;
    (void)site;
#endif
}

static inline P_string P_text_new(uint64_t length, P_text_home home, P_site site) {
#ifdef P_MEMORY_DOMAINS
    P_string text = paper_sequence_new(home, length, 1, P_location(site));
    text->length = length;
    return text;
#else
    (void)home;
    if (length > SIZE_MAX) P_panic(site, "string exceeds address space");
    return (P_string){P_allocate((size_t)length, site), length, true};
#endif
}

static inline void P_text_read(P_string text, uint64_t offset, void *target, size_t count, P_site site) {
#ifdef P_MEMORY_DOMAINS
    paper_buffer_read(text->buffer, paper_domain_of(text), offset, target, count, P_location(site));
#else
    (void)site;
    memcpy(target, text.data + offset, count);
#endif
}

static inline void P_text_copy_range(P_string target, uint64_t destination,
                                     P_string source, uint64_t start, uint64_t count, P_site site) {
    if (!count) return;
#ifdef P_MEMORY_DOMAINS
    unsigned char scratch[512];
    const char *at = P_location(site);
    PaperDomain *from = paper_domain_of(source);
    PaperDomain *to = paper_domain_of(target);
    while (count) {
        size_t chunk = count < sizeof(scratch) ? (size_t)count : sizeof(scratch);
        paper_buffer_read(source->buffer, from, start, scratch, chunk, at);
        paper_buffer_write(target->buffer, to, destination, scratch, chunk, at);
        start += chunk;
        destination += chunk;
        count -= chunk;
    }
#else
    (void)site;
    memcpy((unsigned char *)target.data + destination, source.data + start, (size_t)count);
#endif
}

static inline P_string P_text_range(P_string source, uint64_t start, uint64_t end, P_text_home home, P_site site) {
    P_string target = P_text_new(end - start, home, site);
    P_text_copy_range(target, 0, source, start, end - start, site);
    return target;
}

static inline P_string P_text_join(const P_string *parts, size_t count, P_text_home home, P_site site) {
    uint64_t length = 0;
    for (size_t i = 0; i < count; i++) {
        P_text_export(parts[i], home, site);
        uint64_t amount = P_text_length(parts[i]);
        if (length > UINT64_MAX - amount) P_panic(site, "string length overflow");
        length += amount;
    }
    P_string target = P_text_new(length, home, site);
    uint64_t offset = 0;
    for (size_t i = 0; i < count; i++) {
        uint64_t amount = P_text_length(parts[i]);
        P_text_copy_range(target, offset, parts[i], 0, amount, site);
        offset += amount;
    }
    return target;
}

static inline P_string P_text_concat(P_string left, P_string right, P_text_home home, P_site site) {
    return P_text_join((P_string[]){left, right}, 2, home, site);
}

static inline P_string P_text_from_buffer(const char *buffer, size_t length, P_text_home home, P_site site) {
    P_string text = P_text_new(length, home, site);
#ifdef P_MEMORY_DOMAINS
    paper_buffer_write(text->buffer, paper_domain_of(text), 0, buffer, length, P_location(site));
#else
    memcpy((unsigned char *)text.data, buffer, (size_t)length);
#endif
    return text;
}

static inline P_string P_text_format(P_text_home home, P_site site, const char *format, ...) {
    char buffer[64];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(buffer, sizeof(buffer), format, arguments);
    va_end(arguments);
    if (length < 0 || (size_t)length >= sizeof(buffer)) P_panic(site, "cannot format template substitution");
    return P_text_from_buffer(buffer, (size_t)length, home, site);
}

static inline P_string P_text_float(P_text_home home, P_site site, double value, int digits) {
    if (isnan(value)) return P_text_from_buffer("NaN", 3, home, site);
    if (isinf(value)) return value < 0 ? P_text_from_buffer("-Infinity", 9, home, site)
                                      : P_text_from_buffer("Infinity", 8, home, site);
    if (!value) return P_text_from_buffer("0", 1, home, site);
    char buffer[64];
    int length = 0;
    for (int precision = 1; precision <= digits; precision++) {
        length = snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
        if (length < 0 || (size_t)length >= sizeof(buffer)) P_panic(site, "cannot format template substitution");
        if (digits == 9 ? strtof(buffer, NULL) == (float)value : strtod(buffer, NULL) == value) break;
    }
    return P_text_from_buffer(buffer, (size_t)length, home, site);
}

static inline bool P_text_equal(P_string left, P_string right, P_site site) {
    uint64_t length = P_text_length(left);
    if (length != P_text_length(right)) return false;
#ifdef P_MEMORY_DOMAINS
    unsigned char a[512], b[512];
    for (uint64_t offset = 0; offset < length;) {
        size_t count = length - offset < sizeof(a) ? (size_t)(length - offset) : sizeof(a);
        P_text_read(left, offset, a, count, site);
        P_text_read(right, offset, b, count, site);
        if (memcmp(a, b, count)) return false;
        offset += count;
    }
    return true;
#else
    (void)site;
    return !length || memcmp(left.data, right.data, (size_t)length) == 0;
#endif
}

// Cache offsets into domain buffers without holding a pointer to a movable page.
typedef struct {
    P_string text;
    uint64_t length;
#ifdef P_MEMORY_DOMAINS
    uint64_t offset;
    size_t count;
    unsigned char bytes[256];
#endif
} P_text_view;

static inline unsigned char P_text_byte(P_text_view *view, uint64_t offset, P_site site) {
#ifdef P_MEMORY_DOMAINS
    if (offset < view->offset || offset - view->offset >= view->count) {
        view->offset = offset / sizeof(view->bytes) * sizeof(view->bytes);
        uint64_t length = view->length - view->offset;
        view->count = length < sizeof(view->bytes) ? (size_t)length : sizeof(view->bytes);
        P_text_read(view->text, view->offset, view->bytes, view->count, site);
    }
    return view->bytes[offset - view->offset];
#else
    (void)site;
    return view->text.data[offset];
#endif
}

static inline bool P_text_continuation(unsigned char byte) { return (byte & 0xc0) == 0x80; }

static inline uint32_t P_text_scalar(P_text_view *view, uint64_t *offset, P_site site) {
    unsigned char byte = P_text_byte(view, (*offset)++, site);
    unsigned rest = byte < 0xc2 || byte > 0xf4 ? 0 : byte < 0xe0 ? 1 : byte < 0xf0 ? 2 : 3;
    uint32_t scalar = rest ? byte & (0x7f >> (rest + 1)) : byte;
    uint64_t next = *offset;
    for (unsigned i = 0; i < rest; i++) {
        if (next == view->length) return byte;
        unsigned char tail = P_text_byte(view, next++, site);
        if (!P_text_continuation(tail)) return byte;
        scalar = (scalar << 6) | (tail & 0x3f);
    }
    *offset = next;
    return scalar;
}

static inline P_string P_text_slice(P_string text, __int128 start, __int128 end, P_text_home home, P_site site) {
    uint64_t length = P_text_length(text);
    if (start < 0 || end < start || end > length) P_panic(site, "string slice bounds are out of range");
    P_text_view view = {.text = text, .length = length};
    if ((start < length && P_text_continuation(P_text_byte(&view, (uint64_t)start, site))) ||
        (end < length && P_text_continuation(P_text_byte(&view, (uint64_t)end, site)))) {
        P_panic(site, "string slice bounds must be UTF-8 character boundaries");
    }
    P_text_export(text, home, site);
    return P_text_range(text, (uint64_t)start, (uint64_t)end, home, site);
}

static inline bool P_text_space(uint32_t value) {
    return (value >= 0x09 && value <= 0x0d) || value == 0x20 || value == 0x85 || value == 0xa0 ||
           value == 0x1680 || (value >= 0x2000 && value <= 0x200a) || value == 0x2028 ||
           value == 0x2029 || value == 0x202f || value == 0x205f || value == 0x3000;
}

static inline P_string P_text_trim(P_string text, P_text_home home, P_site site) {
    P_text_export(text, home, site);
    P_text_view view = {.text = text, .length = P_text_length(text)};
    uint64_t start = view.length, end = view.length;
    for (uint64_t cursor = 0; cursor < view.length;) {
        uint64_t offset = cursor;
        if (!P_text_space(P_text_scalar(&view, &cursor, site))) {
            if (start == view.length) start = offset;
            end = cursor;
        }
    }
    return P_text_range(text, start, end, home, site);
}

typedef struct {
    P_text_view text, separator;
    uint64_t start;
    bool done;
} P_text_splitter;

static inline P_text_splitter P_text_split(P_string text, P_string separator, P_text_home home, P_site site) {
    P_text_export(text, home, site);
    return (P_text_splitter){.text = {.text = text, .length = P_text_length(text)},
                             .separator = {.text = separator, .length = P_text_length(separator)}};
}

static inline bool P_text_split_next(P_text_splitter *split, P_string *part, P_text_home home, P_site site) {
    uint64_t start = split->start;
    uint64_t length = split->text.length;
    uint64_t separator = split->separator.length;
    uint64_t end = length;
    if (split->done) return false;
    if (!separator) {
        if (start == length) return false;
        end = start;
        P_text_scalar(&split->text, &end, site);
        split->start = end;
    } else {
        for (uint64_t offset = start; separator <= length - offset; offset++) {
            uint64_t matched = 0;
            while (matched < separator &&
                   P_text_byte(&split->text, offset + matched, site) == P_text_byte(&split->separator, matched, site)) {
                matched++;
            }
            if (matched == separator) {
                end = offset;
                split->start = end + separator;
                break;
            }
        }
        split->done = end == length;
    }
    *part = P_text_range(split->text.text, start, end, home, site);
    return true;
}

#endif
