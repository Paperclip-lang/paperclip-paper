#ifndef PAPER_DOMAIN_TARGET_H
#define PAPER_DOMAIN_TARGET_H

#include "memory.h"

typedef PaperSequence *P_string;

// The memory ABI takes a formatted location. Keep it valid for the duration
// of the synchronous runtime operation without allocating in any Paper domain.
static inline const char *P_location(P_site site) {
    static _Thread_local char location[4096];
    snprintf(location, sizeof(location), "%s:%d:%d", site.path, site.line, site.column);
    return location;
}

static const char P_cleanup_location[] = "<scope exit>";

static inline void P_close_manager(PaperDomain **manager) {
    paper_domain_close(*manager, P_cleanup_location);
}

static inline void P_drop_sequence(PaperSequence *value) {
    if (!value) return;
    paper_buffer_release(value->buffer, paper_domain_of(value), P_cleanup_location);
    paper_domain_free(value);
}

static inline P_string P_text(const char *text, uint64_t length, PaperDomain *home, P_site site) {
    const char *at = P_location(site);
    P_string value = paper_sequence_new(home, length, 1, at);
    value->length = length;
    paper_buffer_write(value->buffer, paper_domain_of(value), 0, text, length, at);
    return value;
}

#define P_TEXT(text, home, site) P_text(text, sizeof(text) - 1, home, (site))

static inline void P_drop14(P_string value) { P_drop_sequence(value); }
static inline void P_cleanup14(P_string *slot) { P_drop14(*slot); }

static inline P_string P_copy14(P_string value, PaperDomain *home, P_site site) {
    if (!value) return NULL;
    const char *at = P_location(site);
    paper_domain_export(value, home, at);
    P_string result = paper_sequence_new(home, value->length, 1, at);
    result->length = value->length;
    paper_buffer_copy(value->buffer, paper_domain_of(value), result->buffer, paper_domain_of(result), value->length, at);
    return result;
}

static inline P_string P_take14(P_string *slot) {
    P_string value = *slot;
    *slot = NULL;
    return value;
}

// A projection may address inline storage or an offset in a managed buffer.
// Retain the sequence, since a buffer can be replaced when a sequence grows.
typedef struct {
    unsigned char *address;
    PaperSequence *sequence;
    PaperDomain *home;
    uint64_t offset;
    bool direct;
} P_place;

static inline P_place P_local_place(void *address) {
    return (P_place){.address = address};
}

static inline P_place P_class_place(void *object) {
    return (P_place){.address = object, .home = paper_domain_of(object)};
}

static inline P_place P_project(P_place place, uint64_t offset) {
    if (place.sequence) place.offset += offset;
    else place.address += offset;
    return place;
}

static inline P_place P_sequence_place(PaperSequence *sequence, __int128 index, uint64_t stride, bool direct, P_site site) {
    uint64_t offset = P_index(index, sequence->length, site) * stride;
    return (P_place){.sequence = sequence, .home = paper_domain_of(sequence), .offset = offset, .direct = direct};
}

static inline void P_read(P_place place, void *target, uint64_t size, P_site site) {
    if (!place.sequence) memcpy(target, place.address, size);
    else if (place.direct) {
        memcpy(target, paper_buffer_direct(place.sequence->buffer, place.home, place.offset, size, P_location(site)), size);
    } else {
        paper_buffer_read(place.sequence->buffer, place.home, place.offset, target, size, P_location(site));
    }
}

static inline void P_write(P_place place, const void *value, uint64_t size, P_site site) {
    if (!place.sequence) memcpy(place.address, value, size);
    else if (place.direct) {
        memcpy(paper_buffer_direct(place.sequence->buffer, place.home, place.offset, size, P_location(site)), value, size);
    } else {
        paper_buffer_write(place.sequence->buffer, place.home, place.offset, value, size, P_location(site));
    }
}

#define P_READ(type, place, site) ({ type p_read; P_read(place, &p_read, sizeof(p_read), (site)); p_read; })

#endif
