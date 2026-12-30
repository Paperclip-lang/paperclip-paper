#ifndef PAPER_NET_H
#define PAPER_NET_H

#include <stdbool.h>
#include <stddef.h>

typedef struct PaperSocket PaperSocket;
typedef struct { char **items; size_t length, capacity; } PaperDnsList;
typedef struct { char *data; size_t length; char address[1025]; int port; } PaperNetPacket;

PaperSocket *paper_net_open(const char *host, int port, int operation, const char *at);
PaperSocket *paper_net_accept(PaperSocket *listener, const char *at);
void paper_net_retain(PaperSocket *socket);
void paper_net_release(PaperSocket *socket);
int paper_net_port(PaperSocket *socket, const char *at);
void paper_net_shutdown(PaperSocket *socket, const char *at);
// Blocking socket I/O for protocol adapters. Negative results preserve the native error.
int paper_net_recv_some(PaperSocket *socket, char *data, size_t limit);
int paper_net_send_some(PaperSocket *socket, const char *data, size_t limit);
size_t paper_net_read(PaperSocket *socket, char *data, size_t limit, const char *at);
void paper_net_write(PaperSocket *socket, const char *data, size_t length, const char *at);
void paper_net_send(PaperSocket *socket, const char *data, size_t length,
                    const char *host, int port, const char *at);
void paper_net_receive(PaperSocket *socket, PaperNetPacket *packet, size_t limit, const char *at);

PaperDnsList paper_dns_lookup(const char *host, int family, const char *at);
void paper_dns_reverse(const char *address, char *host, size_t limit, const char *at);
PaperDnsList paper_dns_resolve_ns(const char *host, const char *at);
void paper_dns_free(PaperDnsList list);

enum { PAPER_NET_CONNECT = 1, PAPER_NET_LISTEN = 2, PAPER_NET_BIND = 3 };

#endif
