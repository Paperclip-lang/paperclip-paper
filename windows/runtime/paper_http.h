#ifndef PAPER_HTTP_H
#define PAPER_HTTP_H

#include "paper_net.h"

enum { PAPER_HTTP_LINE_LIMIT = 8192, PAPER_HTTP_BODY_LIMIT = 16 * 1024 * 1024 };

typedef struct {
    char *data;
    size_t length, capacity;
} PaperHttpBytes;

typedef struct {
    char *method, *target;
    PaperHttpBytes headers, body;
    const char *error;
    int status;
} PaperHttpMessage;

PaperHttpMessage paper_http_request(const char *method, const char *url, const char *body, size_t length,
                                    char *const *headers, size_t count, const char *at);
PaperHttpMessage paper_http_read_request(PaperSocket *socket, const char *at);
const char *paper_http_respond(PaperSocket *socket, int status, const char *body, size_t length,
                               char *const *headers, size_t count, const char *at);
typedef struct PaperHttpInput PaperHttpInput;
typedef struct PaperHttpOutput PaperHttpOutput;

PaperHttpMessage paper_http_read_request_stream(PaperSocket *socket, PaperHttpInput **body, const char *at);
PaperHttpMessage paper_http_get_stream(const char *url, char *const *headers, size_t count,
                                      PaperHttpInput **body, const char *at);
PaperHttpOutput *paper_http_open_request(const char *method, const char *url,
                                        char *const *headers, size_t count, const char *at);
PaperHttpOutput *paper_http_respond_stream(PaperSocket *socket, int status,
                                          char *const *headers, size_t count, const char *at);
PaperHttpMessage paper_http_read_response_stream(PaperHttpOutput *output, PaperHttpInput **body, const char *at);
size_t paper_http_stream_read(void *state, char *data, size_t limit, const char *at);
void paper_http_stream_write(void *state, const char *data, size_t length, const char *at);
void paper_http_stream_end(void *state, const char *at);
void paper_http_input_drop(void *state);
void paper_http_output_drop(void *state);

bool paper_http_header(const char *headers, const char *name, const char **value, size_t *length);
void paper_http_free(PaperHttpMessage message);

#endif
