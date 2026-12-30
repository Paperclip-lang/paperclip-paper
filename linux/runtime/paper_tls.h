#ifndef PAPER_TLS_H
#define PAPER_TLS_H

#include "paper_net.h"

typedef struct PaperTls PaperTls;

// The caller keeps the socket live until it closes the TLS session.
PaperTls *paper_tls_connect(PaperSocket *socket, const char *host, const char **error);
size_t paper_tls_read(PaperTls *tls, char *data, size_t limit, const char *at);
void paper_tls_write(PaperTls *tls, const char *data, size_t length, const char *at);
void paper_tls_close(PaperTls *tls);

#endif
