#ifndef PAPER_PROCESS_TARGET_H
#define PAPER_PROCESS_TARGET_H

#include "paper_process.h"

static inline const char *P_process_site(P_site site) {
#ifdef P_MEMORY_DOMAINS
    return P_location(site);
#else
    static _Thread_local char location[4096];
    snprintf(location, sizeof(location), "%s:%d:%d", site.path, site.line, site.column);
    return location;
#endif
}

static inline P_string P_process_string(const char *text, P_text_home home, P_site site) {
    size_t length = strlen(text);
#ifdef P_MEMORY_DOMAINS
    return P_text(text, length, home, site);
#else
    P_string value = P_text_new(length, home, site);
    memcpy((unsigned char *)value.data, text, length);
    return value;
#endif
}

static inline char *P_process_input(P_string input, P_site site) {
    uint64_t length = P_text_length(input);
    if (length >= SIZE_MAX) P_panic(site, "process argument exceeds address space");
    char *text = P_allocate((size_t)length + 1, site);
    if (length) P_text_read(input, 0, text, (size_t)length, site);
    if (memchr(text, 0, (size_t)length)) P_panic(site, "process argument contains a NUL byte");
    return text;
}

static inline char *P_process_key(P_string input, P_site site) {
    char *key = P_process_input(input, site);
    if (!*key || strchr(key, '=')) P_panic(site, "invalid environment variable name");
    return key;
}

#ifdef P_MEMORY_DOMAINS
static inline PaperSequence *P_process_argv(P_text_home home, P_site site) {
    const char *at = P_process_site(site);
    size_t count = paper_process_arg_count();
    PaperSequence *result = paper_sequence_new(home, count, sizeof(P_string), at);
    result->length = count;
    for (size_t i = 0; i < count; i++) {
        char *arg = paper_process_arg(i, at);
        P_string text = P_process_string(arg, home, site);
        free(arg);
        paper_buffer_write(result->buffer, paper_domain_of(result), i * sizeof(text), &text, sizeof(text), at);
    }
    return result;
}
#endif

static inline P_string P_process_platform(P_text_home home, P_site site) {
#ifdef _WIN32
    return P_process_string("win32", home, site);
#else
    return P_process_string("linux", home, site);
#endif
}

static inline P_string P_process_cwd(P_text_home home, P_site site) {
    char *directory = paper_process_cwd(P_process_site(site));
    P_string result = P_process_string(directory, home, site);
    free(directory);
    return result;
}

static inline void P_process_chdir(P_string input, P_site site) {
    char *directory = P_process_input(input, site);
    paper_process_chdir(directory, P_process_site(site));
    free(directory);
}

static inline int32_t P_process_system(P_string input, P_site site) {
    char *command = P_process_input(input, site);
    int32_t status = paper_process_system(command, P_process_site(site));
    free(command);
    return status;
}

static inline P_string P_process_env(P_string input, P_text_home home, P_site site) {
    char *key = P_process_key(input, site);
    char *value = paper_process_getenv(key, P_process_site(site));
    P_string result = P_process_string(value ? value : "", home, site);
    free(value);
    free(key);
    return result;
}

static inline bool P_process_has(P_string input, P_site site) {
    char *key = P_process_key(input, site);
    char *value = paper_process_getenv(key, P_process_site(site));
    bool present = value != NULL;
    free(value);
    free(key);
    return present;
}

static inline void P_process_set(P_string name, P_string input, P_site site) {
    char *key = P_process_key(name, site);
    char *value = P_process_input(input, site);
    paper_process_setenv(key, value, P_process_site(site));
    free(value);
    free(key);
}

static inline void P_process_unset(P_string input, P_site site) {
    char *key = P_process_key(input, site);
    paper_process_setenv(key, NULL, P_process_site(site));
    free(key);
}

#endif
