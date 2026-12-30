#include "paper_http.h"
#include "paper_tls.h"

#include <stdatomic.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    LINE_LIMIT = PAPER_HTTP_LINE_LIMIT,
    HEADER_LIMIT = 65536,
    BODY_LIMIT = PAPER_HTTP_BODY_LIMIT,
    CHUNK_METADATA_LIMIT = 1024 * 1024,
};

typedef struct {
    PaperSocket *socket;
    PaperTls *tls;
    atomic_size_t references;
} Connection;

typedef struct {
    Connection *connection;
    const char *at;
    char data[8192];
    size_t begin, end;
} Reader;

typedef struct {
    size_t length;
    bool has_length, chunked, host, expect;
} Framing;

typedef struct {
    size_t left, metadata;
    bool chunked, terminator, until_eof, done;
} Body;

struct PaperHttpInput { Reader reader; Body body; };
struct PaperHttpOutput {
    Connection *connection;
    char *method;
    bool ended, received;
};

static _Noreturn void protocol_error(const char *at, const char *error) {
    fprintf(stderr, "%s: runtime error: HTTP: %s\n", at, error);
    exit(1);
}

typedef struct {
    char *host, *authority, *target;
    int port;
    bool secure;
} Url;

static _Noreturn void no_memory(const char *at) {
    protocol_error(at, "out of memory");
}

static Connection *own_connection(PaperSocket *socket, PaperTls *tls, const char *at) {
    Connection *connection = malloc(sizeof(*connection));
    if (!connection) no_memory(at);
    connection->socket = socket;
    connection->tls = tls;
    atomic_init(&connection->references, 1);
    return connection;
}

static Connection *plain_connection(PaperSocket *socket, const char *at) {
    paper_net_retain(socket);
    return own_connection(socket, NULL, at);
}

static void retain_connection(Connection *connection) {
    atomic_fetch_add_explicit(&connection->references, 1, memory_order_relaxed);
}

static void release_connection(Connection *connection) {
    if (atomic_fetch_sub_explicit(&connection->references, 1, memory_order_acq_rel) != 1) return;
    if (connection->tls) paper_tls_close(connection->tls);
    paper_net_release(connection->socket);
    free(connection);
}

static size_t read_connection(Connection *connection, char *data, size_t limit, const char *at) {
    if (connection->tls) return paper_tls_read(connection->tls, data, limit, at);
    return paper_net_read(connection->socket, data, limit, at);
}

static void write_connection(Connection *connection, const char *data, size_t length, const char *at) {
    if (connection->tls) paper_tls_write(connection->tls, data, length, at);
    else paper_net_write(connection->socket, data, length, at);
}

static bool append(PaperHttpBytes *bytes, const char *data, size_t size, size_t limit, const char *at) {
    if (size > limit - bytes->length) return false;
    size_t needed = bytes->length + size;
    if (needed > bytes->capacity) {
        size_t capacity = bytes->capacity ? bytes->capacity * 2 : 1024;
        if (capacity < needed) capacity = needed;
        if (capacity > limit) capacity = limit;
        char *larger = realloc(bytes->data, capacity + 1);
        if (!larger) no_memory(at);
        bytes->data = larger;
        bytes->capacity = capacity;
    }
    if (size) {
        memcpy(bytes->data + bytes->length, data, size);
        bytes->data[needed] = 0;
    }
    bytes->length = needed;
    return true;
}

static char *duplicate(const char *source, size_t length, const char *at) {
    char *copy = malloc(length + 1);
    if (!copy) no_memory(at);
    memcpy(copy, source, length);
    copy[length] = 0;
    return copy;
}

static unsigned char lower(unsigned char value) {
    if (value >= 'A' && value <= 'Z') return value + 'a' - 'A';
    return value;
}

static bool same(const char *text, size_t size, const char *expected) {
    if (size != strlen(expected)) return false;
    for (size_t i = 0; i < size; i++) {
        if (lower((unsigned char)text[i]) != lower((unsigned char)expected[i])) return false;
    }
    return true;
}

static bool token_char(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           (c != 0 && strchr("!#$%&'*+-.^_\x60|~", c) != NULL);
}

static bool token(const char *begin, size_t size) {
    if (!size) return false;
    for (size_t i = 0; i < size; i++) {
        if (!token_char((unsigned char)begin[i])) return false;
    }
    return true;
}

static bool visible_target(const char *text) {
    for (; *text; text++) {
        unsigned char c = (unsigned char)*text;
        if (c <= 32 || c >= 127 || c == '#' || c == '\\') return false;
    }
    return true;
}

static bool decimal(const char *text, size_t limit, size_t *number) {
    if (!*text) return false;
    size_t value = 0;
    for (; *text; text++) {
        if (*text < '0' || *text > '9') return false;
        size_t digit = (size_t)(*text - '0');
        if (digit > limit || value > (limit - digit) / 10) return false;
        value = value * 10 + digit;
    }
    *number = value;
    return true;
}

static void free_url(Url url) {
    free(url.host);
    free(url.authority);
    free(url.target);
}

static const char *parse_url(const char *input, Url *url, const char *at) {
    size_t n = strlen(input);
    if (n > LINE_LIMIT) return "HTTP URL exceeds limit";
    size_t prefix;
    if (n >= 8 && same(input, 8, "https://")) {
        url->secure = true;
        prefix = 8;
    } else if (n >= 7 && same(input, 7, "http://")) prefix = 7;
    else return "expected an http:// or https:// URL";
    const char *authority = input + prefix;
    const char *tail = authority + strcspn(authority, "/?#");
    if (authority == tail) return "URL is missing a host";
    const char *host = authority, *end = tail, *port = NULL;
    if (*host == '[') {
        host++;
        end = memchr(host, ']', (size_t)(tail - host));
        if (!end || end == host || !memchr(host, ':', (size_t)(end - host))) return "invalid IPv6 host";
        if (end + 1 < tail) {
            if (end[1] != ':') return "invalid URL authority";
            port = end + 2;
        }
    } else {
        const char *colon = memchr(host, ':', (size_t)(tail - host));
        if (colon) {
            end = colon;
            port = colon + 1;
        }
    }
    if (host == end) return "URL is missing a host";
    for (const char *p = host; p < end; p++) {
        unsigned char c = lower((unsigned char)*p);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
              (*authority == '[' && c == ':'))) return "invalid URL host";
    }
    url->port = url->secure ? 443 : 80;
    if (port) {
        size_t length = (size_t)(tail - port);
        char digits[6];
        size_t value;
        if (!length || length >= sizeof(digits)) return "invalid URL port";
        memcpy(digits, port, length);
        digits[length] = 0;
        if (!decimal(digits, 65535, &value) || !value) return "invalid URL port";
        url->port = (int)value;
    }
    size_t target_length = strcspn(tail, "#");
    if (*tail != '/') {
        url->target = malloc(target_length + 2);
        if (!url->target) no_memory(at);
        url->target[0] = '/';
        memcpy(url->target + 1, tail, target_length);
        url->target[target_length + 1] = 0;
    } else url->target = duplicate(tail, target_length, at);
    if (!visible_target(url->target)) return "invalid request target";
    url->host = duplicate(host, (size_t)(end - host), at);
    url->authority = duplicate(authority, (size_t)(tail - authority), at);
    return NULL;
}

static size_t available(Reader *reader) {
    if (reader->begin == reader->end) {
        reader->begin = 0;
        reader->end = read_connection(reader->connection, reader->data, sizeof(reader->data), reader->at);
    }
    return reader->end - reader->begin;
}

static const char *read_line(Reader *reader, char line[LINE_LIMIT + 1], size_t *size) {
    *size = 0;
    for (;;) {
        if (!available(reader)) return "unexpected end of HTTP message";
        unsigned char c = (unsigned char)reader->data[reader->begin++];
        if (c == '\r') {
            if (!available(reader) || reader->data[reader->begin++] != '\n') return "expected CRLF in HTTP message";
            line[*size] = 0;
            return NULL;
        }
        if (c == '\n' || c == 0) return "invalid byte in HTTP line";
        if (*size == LINE_LIMIT) return "HTTP line is too long";
        line[(*size)++] = (char)c;
    }
}

static bool header_parts(const char *line, size_t size, size_t *key, const char **value, size_t *length) {
    const char *colon = memchr(line, ':', size);
    if (!colon || !token(line, (size_t)(colon - line))) return false;
    const char *end = line + size;
    const char *start = colon + 1;
    for (const char *p = start; p < end; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c < 32 && c != '\t') || c == 127) return false;
    }
    while (start < end && (*start == ' ' || *start == '\t')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
    *key = (size_t)(colon - line);
    *value = start;
    *length = (size_t)(end - start);
    return true;
}

static bool framing_field(const char *field, size_t key) {
    return same(field, key, "Content-Length") || same(field, key, "Transfer-Encoding");
}

static const char *read_headers(Reader *reader, PaperHttpBytes *headers, Framing *framing, size_t limit) {
    char line[LINE_LIMIT + 1];
    size_t size;
    for (;;) {
        const char *error = read_line(reader, line, &size);
        if (error || !size) return error;
        size_t key, length;
        const char *value;
        if (!header_parts(line, size, &key, &value, &length)) return "invalid HTTP header";
        if (same(line, key, "Content-Length")) {
            if (framing->has_length || framing->chunked) return "ambiguous HTTP body framing";
            size_t end = (size_t)(value - line) + length;
            char saved = line[end];
            line[end] = 0;
            bool valid = decimal(value, limit, &framing->length);
            line[end] = saved;
            if (!valid) return "invalid or oversized Content-Length";
            framing->has_length = true;
        } else if (same(line, key, "Transfer-Encoding")) {
            if (framing->chunked || framing->has_length) return "ambiguous HTTP body framing";
            if (!same(value, length, "chunked")) return "unsupported HTTP transfer encoding";
            framing->chunked = true;
        } else if (same(line, key, "Host")) {
            if (framing->host || !length) return "invalid or duplicate Host header";
            framing->host = true;
        } else if (same(line, key, "Expect")) framing->expect = true;
        if (!append(headers, line, size, HEADER_LIMIT, reader->at) ||
            !append(headers, "\r\n", 2, HEADER_LIMIT, reader->at)) return "HTTP headers exceed limit";
    }
}

bool paper_http_header(const char *headers, const char *name, const char **value, size_t *length) {
    if (!token(name, strlen(name))) return false;
    while (*headers) {
        const char *end = strstr(headers, "\r\n");
        if (!end) end = headers + strlen(headers);
        size_t key;
        if (!header_parts(headers, (size_t)(end - headers), &key, value, length)) return false;
        if (same(headers, key, name)) return true;
        headers = *end ? end + 2 : end;
    }
    return false;
}

static bool chunk_size(const char *line, size_t limit, size_t *length) {
    const unsigned char *p = (const unsigned char *)line;
    size_t value = 0;
    while (*p && *p != ';') {
        unsigned char c = lower(*p);
        size_t digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else return false;
        if (digit > limit || value > (limit - digit) / 16) return false;
        value = value * 16 + digit;
        p++;
    }
    if (p == (const unsigned char *)line) return false;
    for (; *p; p++) if (*p < 32 || *p == 127) return false;
    *length = value;
    return true;
}

static const char *read_trailers(Reader *reader, char line[LINE_LIMIT + 1]) {
    size_t trailers = 0;
    for (;;) {
        size_t size, key, length;
        const char *value;
        const char *error = read_line(reader, line, &size);
        if (error || !size) return error;
        trailers += size + 2;
        if (trailers > HEADER_LIMIT) return "HTTP trailers exceed limit";
        if (!header_parts(line, size, &key, &value, &length) || framing_field(line, key))
            return "invalid HTTP trailer";
    }
}

static Body body_for(Framing framing, bool response) {
    return (Body){
        .left = framing.length,
        .chunked = framing.chunked,
        .until_eof = response && !framing.has_length && !framing.chunked,
    };
}

static const char *next_body(Reader *reader, Body *body, size_t *count, size_t chunk_limit, bool buffered) {
    *count = 0;
    if (body->done) return NULL;
    if (body->chunked && !body->left) {
        if (body->terminator) {
            if (!available(reader) || reader->data[reader->begin++] != '\r' ||
                !available(reader) || reader->data[reader->begin++] != '\n') return "missing HTTP chunk terminator";
        }
        char line[LINE_LIMIT + 1];
        size_t size;
        const char *error = read_line(reader, line, &size);
        if (error) return error;
        if (buffered) {
            body->metadata += size + 2;
            if (body->metadata > CHUNK_METADATA_LIMIT) return "HTTP chunk metadata exceeds limit";
        }
        if (!chunk_size(line, chunk_limit, &body->left)) return "invalid or oversized HTTP chunk";
        if (!body->left) {
            body->done = true;
            return read_trailers(reader, line);
        }
        body->terminator = true;
    }
    if (!body->until_eof && !body->left) {
        body->done = true;
        return NULL;
    }
    *count = available(reader);
    if (!*count) {
        body->done = true;
        return body->until_eof ? NULL : "truncated HTTP body";
    }
    if (!body->until_eof && *count > body->left) *count = body->left;
    return NULL;
}

static void consume(Reader *reader, Body *body, size_t count) {
    reader->begin += count;
    if (!body->until_eof) body->left -= count;
}

static const char *buffer_body(Reader *reader, Body *body, PaperHttpBytes *bytes) {
    for (;;) {
        size_t count;
        const char *error = next_body(reader, body, &count, BODY_LIMIT - bytes->length, true);
        if (error || !count) return error;
        if (!append(bytes, reader->data + reader->begin, count, BODY_LIMIT, reader->at)) return "HTTP body exceeds limit";
        consume(reader, body, count);
    }
}

static PaperHttpInput *stream_body(Reader *reader, Body body) {
    PaperHttpInput *input = malloc(sizeof(*input));
    if (!input) no_memory(reader->at);
    retain_connection(reader->connection);
    *input = (PaperHttpInput){*reader, body};
    return input;
}

size_t paper_http_stream_read(void *state, char *data, size_t limit, const char *at) {
    if (!state) return 0;
    PaperHttpInput *input = state;
    Reader *reader = &input->reader;
    reader->at = at;
    size_t count;
    const char *error = next_body(reader, &input->body, &count, SIZE_MAX, false);
    if (error) protocol_error(at, error);
    if (!count) return 0;
    if (count > limit) count = limit;
    memcpy(data, reader->data + reader->begin, count);
    consume(reader, &input->body, count);
    return count;
}

void paper_http_input_drop(void *state) {
    if (!state) return;
    PaperHttpInput *input = state;
    release_connection(input->reader.connection);
    free(input);
}

static bool http_version(const char *text) {
    return !strcmp(text, "HTTP/1.1") || !strcmp(text, "HTTP/1.0");
}

static PaperHttpMessage read_request(Connection *connection, PaperHttpInput **input, const char *at) {
    Reader reader = {.connection = connection, .at = at};
    PaperHttpMessage message = {0};
    char line[LINE_LIMIT + 1];
    size_t size;
    message.error = read_line(&reader, line, &size);
    if (message.error) return message;
    char *target = strchr(line, ' ');
    char *version = target ? strchr(target + 1, ' ') : NULL;
    if (!target || !version || !token(line, (size_t)(target - line)) || !http_version(version + 1)) {
        message.error = "invalid HTTP request line";
        return message;
    }
    *target++ = 0;
    *version++ = 0;
    if ((*target != '/' && strcmp(target, "*")) || !visible_target(target)) {
        message.error = "invalid HTTP request target";
        return message;
    }
    message.method = duplicate(line, strlen(line), at);
    message.target = duplicate(target, strlen(target), at);
    bool needs_host = !strcmp(version, "HTTP/1.1");
    Framing framing = {0};
    message.error = read_headers(&reader, &message.headers, &framing, input ? SIZE_MAX : BODY_LIMIT);
    if (!message.error && needs_host && !framing.host) message.error = "HTTP request is missing Host";
    if (!message.error && framing.expect) message.error = "HTTP Expect is unsupported";
    if (!message.error) {
        Body body = body_for(framing, false);
        if (input) *input = stream_body(&reader, body);
        else message.error = buffer_body(&reader, &body, &message.body);
    }
    return message;
}

PaperHttpMessage paper_http_read_request_stream(PaperSocket *socket, PaperHttpInput **body, const char *at) {
    Connection *connection = plain_connection(socket, at);
    PaperHttpMessage message = read_request(connection, body, at);
    release_connection(connection);
    return message;
}

PaperHttpMessage paper_http_read_request(PaperSocket *socket, const char *at) {
    return paper_http_read_request_stream(socket, NULL, at);
}

static bool response_status(char *line, size_t size, int *status) {
    if (size < 12 || line[8] != ' ') return false;
    line[8] = 0;
    if (!http_version(line) || (size > 12 && line[12] != ' ')) return false;
    for (size_t i = 13; i < size; i++) {
        unsigned char c = (unsigned char)line[i];
        if ((c < 32 && c != '\t') || c == 127) return false;
    }
    line[12] = 0;
    size_t value;
    if (!decimal(line + 9, 599, &value) || value < 100) return false;
    *status = (int)value;
    return true;
}

static bool bodyless(int status) { return status == 204 || status == 205 || status == 304; }

static const char *read_response(Reader *reader, PaperHttpMessage *message, const char *method, PaperHttpInput **input) {
    for (int i = 0; i <= 16; i++) {
        char line[LINE_LIMIT + 1];
        size_t size;
        const char *error = read_line(reader, line, &size);
        if (error) return error;
        if (!response_status(line, size, &message->status)) return "invalid HTTP response status line";
        Framing framing = {0};
        message->headers.length = 0;
        error = read_headers(reader, &message->headers, &framing, input ? SIZE_MAX : BODY_LIMIT);
        if (error) return error;
        if (message->status == 101) return "HTTP upgrade is unsupported";
        if (message->status < 200) continue;
        Body body = {.done = true};
        if (strcmp(method, "HEAD") && !bodyless(message->status)) body = body_for(framing, true);
        if (!input) return buffer_body(reader, &body, &message->body);
        *input = stream_body(reader, body);
        return NULL;
    }
    return "too many informational HTTP responses";
}

enum OutFraming { NO_LENGTH, CONTENT_LENGTH, CHUNKED };

static const char *write_headers(PaperHttpBytes *envelope, char *const *headers, size_t count,
                                 size_t length, enum OutFraming framing, const char *at) {
    for (size_t i = 0; i < count; i++) {
        const char *line = headers[i];
        size_t size = strlen(line), key, value_length;
        const char *value;
        if (size > LINE_LIMIT || !header_parts(line, size, &key, &value, &value_length))
            return "invalid outgoing HTTP header";
        if (framing_field(line, key) || same(line, key, "Host") || same(line, key, "Connection") ||
            same(line, key, "Expect") || same(line, key, "Upgrade")) return "reserved outgoing HTTP header";
        if (!append(envelope, line, size, HEADER_LIMIT, at) ||
            !append(envelope, "\r\n", 2, HEADER_LIMIT, at)) return "outgoing HTTP headers exceed limit";
    }
    char final[128];
    int size;
    if (framing == CHUNKED) size = snprintf(final, sizeof(final), "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
    else if (framing == CONTENT_LENGTH) size = snprintf(final, sizeof(final), "Content-Length: %zu\r\nConnection: close\r\n\r\n", length);
    else size = snprintf(final, sizeof(final), "Connection: close\r\n\r\n");
    if (!append(envelope, final, (size_t)size, HEADER_LIMIT, at)) return "outgoing HTTP headers exceed limit";
    return NULL;
}

static Connection *open_request(const char *method, const char *url, size_t length, enum OutFraming framing,
                                 char *const *headers, size_t count, const char **error, const char *at) {
    size_t method_size = strlen(method);
    if (method_size > 64 || !token(method, method_size) || same(method, method_size, "CONNECT")) {
        *error = "invalid or unsupported HTTP method";
        return NULL;
    }
    Url parsed = {0};
    *error = parse_url(url, &parsed, at);
    PaperHttpBytes envelope = {0};
    if (!*error) {
        char first[LINE_LIMIT + 3];
        int size = snprintf(first, sizeof(first), "%s %s HTTP/1.1\r\n", method, parsed.target);
        if (size < 0 || size >= (int)sizeof(first)) *error = "outgoing HTTP request line exceeds limit";
        else {
            append(&envelope, first, (size_t)size, HEADER_LIMIT, at);
            append(&envelope, "Host: ", 6, HEADER_LIMIT, at);
            append(&envelope, parsed.authority, strlen(parsed.authority), HEADER_LIMIT, at);
            append(&envelope, "\r\n", 2, HEADER_LIMIT, at);
            *error = write_headers(&envelope, headers, count, length, framing, at);
        }
    }
    Connection *connection = NULL;
    if (!*error) {
        PaperSocket *socket = paper_net_open(parsed.host, parsed.port, PAPER_NET_CONNECT, at);
        PaperTls *tls = parsed.secure ? paper_tls_connect(socket, parsed.host, error) : NULL;
        if (*error) paper_net_release(socket);
        else {
            connection = own_connection(socket, tls, at);
            write_connection(connection, envelope.data, envelope.length, at);
        }
    }
    free(envelope.data);
    free_url(parsed);
    return connection;
}

static PaperHttpMessage response_from(Connection *connection, const char *method, PaperHttpInput **body, const char *at) {
    PaperHttpMessage message = {0};
    Reader reader = {.connection = connection, .at = at};
    message.error = read_response(&reader, &message, method, body);
    if (message.error) message.status = 0;
    return message;
}

PaperHttpMessage paper_http_request(const char *method, const char *url, const char *body, size_t length,
                                    char *const *headers, size_t count, const char *at) {
    PaperHttpMessage message = {0};
    if (length > BODY_LIMIT) {
        message.error = "HTTP body exceeds limit";
        return message;
    }
    Connection *connection = open_request(method, url, length, CONTENT_LENGTH, headers, count, &message.error, at);
    if (!connection) return message;
    if (length) write_connection(connection, body, length, at);
    message = response_from(connection, method, NULL, at);
    release_connection(connection);
    return message;
}

PaperHttpMessage paper_http_get_stream(const char *url, char *const *headers, size_t count,
                                      PaperHttpInput **body, const char *at) {
    PaperHttpMessage message = {0};
    Connection *connection = open_request("GET", url, 0, CONTENT_LENGTH, headers, count, &message.error, at);
    if (!connection) return message;
    message = response_from(connection, "GET", body, at);
    release_connection(connection);
    return message;
}

static const char *reason_phrase(int status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 417: return "Expectation Failed";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "";
    }
}

static const char *send_response_headers(PaperSocket *socket, int status, size_t length, enum OutFraming framing,
                                         char *const *headers, size_t count, const char *at) {
    if (status < 200 || status > 599) return "invalid HTTP response status";
    PaperHttpBytes envelope = {0};
    char line[128];
    int size = snprintf(line, sizeof(line), "HTTP/1.1 %d %s\r\n", status, reason_phrase(status));
    append(&envelope, line, (size_t)size, HEADER_LIMIT, at);
    const char *error = write_headers(&envelope, headers, count, length, framing, at);
    if (!error) paper_net_write(socket, envelope.data, envelope.length, at);
    free(envelope.data);
    return error;
}

const char *paper_http_respond(PaperSocket *socket, int status, const char *body, size_t length,
                               char *const *headers, size_t count, const char *at) {
    if (length > BODY_LIMIT) return "HTTP body exceeds limit";
    if (length && bodyless(status)) return "this HTTP response status cannot carry a body";
    enum OutFraming framing = status == 204 || status == 304 ? NO_LENGTH : CONTENT_LENGTH;
    const char *error = send_response_headers(socket, status, length, framing, headers, count, at);
    if (!error) {
        if (length) paper_net_write(socket, body, length, at);
        paper_net_shutdown(socket, at);
    }
    return error;
}

static PaperHttpOutput *stream_output(Connection *connection, char *method, const char *at) {
    PaperHttpOutput *output = malloc(sizeof(*output));
    if (!output) no_memory(at);
    *output = (PaperHttpOutput){.connection = connection, .method = method};
    return output;
}

PaperHttpOutput *paper_http_open_request(const char *method, const char *url,
                                        char *const *headers, size_t count, const char *at) {
    const char *error;
    Connection *connection = open_request(method, url, 0, CHUNKED, headers, count, &error, at);
    if (error) protocol_error(at, error);
    return stream_output(connection, duplicate(method, strlen(method), at), at);
}

PaperHttpOutput *paper_http_respond_stream(PaperSocket *socket, int status,
                                          char *const *headers, size_t count, const char *at) {
    if (bodyless(status)) protocol_error(at, "this HTTP response status cannot carry a streamed body");
    const char *error = send_response_headers(socket, status, 0, CHUNKED, headers, count, at);
    if (error) protocol_error(at, error);
    return stream_output(plain_connection(socket, at), NULL, at);
}

void paper_http_stream_write(void *state, const char *data, size_t length, const char *at) {
    PaperHttpOutput *output = state;
    if (!length) return;
    char line[sizeof(length) * 2 + 3];
    int count = snprintf(line, sizeof(line), "%zx\r\n", length);
    write_connection(output->connection, line, (size_t)count, at);
    write_connection(output->connection, data, length, at);
    write_connection(output->connection, "\r\n", 2, at);
}

void paper_http_stream_end(void *state, const char *at) {
    PaperHttpOutput *output = state;
    write_connection(output->connection, "0\r\n\r\n", 5, at);
    output->ended = true;
    if (!output->method) paper_net_shutdown(output->connection->socket, at);
}

void paper_http_output_drop(void *state) {
    PaperHttpOutput *output = state;
    release_connection(output->connection);
    free(output->method);
    free(output);
}

PaperHttpMessage paper_http_read_response_stream(PaperHttpOutput *output, PaperHttpInput **body, const char *at) {
    if (!output->method || !output->ended || output->received)
        protocol_error(at, "readResponse requires a finished upload whose response has not been read");
    output->received = true;
    return response_from(output->connection, output->method, body, at);
}

void paper_http_free(PaperHttpMessage message) {
    free(message.method);
    free(message.target);
    free(message.headers.data);
    free(message.body.data);
}
