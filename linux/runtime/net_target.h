#ifndef PAPER_NET_TARGET_H
#define PAPER_NET_TARGET_H

#include "paper_net.h"

typedef struct { PaperSocket *socket; } P_NetSocket;
typedef struct { P_string data, address; int32_t port; } P_NetDatagram;

static inline char *P_net_input(P_string value, bool bytes, P_site at) {
    uint64_t length = P_text_length(value);
    if (length >= SIZE_MAX) P_panic(at, "network argument is too large");
    char *text = P_allocate((size_t)length + 1, at);
    if (length) P_text_read(value, 0, text, (size_t)length, at);
    if (!bytes && memchr(text, 0, (size_t)length)) P_panic(at, "hostname contains a NUL byte");
    return text;
}

static inline P_NetSocket *P_net_socket(PaperSocket *native, PaperDomain *home, P_site at) {
    P_NetSocket *result = paper_domain_alloc(home, sizeof(*result), P_location(at));
    result->socket = native;
    return result;
}

static inline void P_net_drop(P_NetSocket *value) {
    if (!value) return;
    paper_net_release(value->socket);
    paper_domain_free(value);
}

static inline P_NetSocket *P_net_copy(P_NetSocket *value, PaperDomain *home, P_site at) {
    if (!value) return NULL;
    paper_domain_export(value, home, P_location(at));
    paper_net_retain(value->socket);
    return P_net_socket(value->socket, home, at);
}

static inline P_NetSocket *P_net_open(P_string host, int32_t port, int operation, PaperDomain *home, P_site at) {
    char *name = P_net_input(host, false, at);
    PaperSocket *socket = paper_net_open(name, port, operation, P_location(at));
    free(name);
    return P_net_socket(socket, home, at);
}

static inline P_NetSocket *P_net_connect(P_string host, int32_t port, PaperDomain *home, P_site at) {
    return P_net_open(host, port, PAPER_NET_CONNECT, home, at);
}

static inline P_NetSocket *P_net_listen(P_string host, int32_t port, PaperDomain *home, P_site at) {
    return P_net_open(host, port, PAPER_NET_LISTEN, home, at);
}

static inline P_NetSocket *P_net_bind(P_string host, int32_t port, PaperDomain *home, P_site at) {
    return P_net_open(host, port, PAPER_NET_BIND, home, at);
}

static inline P_NetSocket *P_net_accept(P_NetSocket *listener, PaperDomain *home, P_site at) {
    return P_net_socket(paper_net_accept(listener->socket, P_location(at)), home, at);
}

static inline int32_t P_net_port(P_NetSocket *socket, P_site at) {
    return paper_net_port(socket->socket, P_location(at));
}

static inline void P_net_shutdown(P_NetSocket *socket, P_site at) {
    paper_net_shutdown(socket->socket, P_location(at));
}

static inline void P_net_close(P_NetSocket *socket, P_site at) {
    (void)at;
    P_net_drop(socket);
}

static inline P_string P_net_read(P_NetSocket *socket, int32_t limit, PaperDomain *home, P_site at) {
    if (limit <= 0 || limit > 16 * 1024 * 1024) P_panic(at, "TCP read limit must be between 1 and 16777216 bytes");
    char *data = P_allocate((size_t)limit, at);
    size_t length = paper_net_read(socket->socket, data, (size_t)limit, P_location(at));
    P_string value = P_text(data, length, home, at);
    free(data);
    return value;
}

static inline void P_net_write(P_NetSocket *socket, P_string payload, P_site at) {
    char *data = P_net_input(payload, true, at);
    paper_net_write(socket->socket, data, P_text_length(payload), P_location(at));
    free(data);
}

static inline void P_net_send(P_NetSocket *socket, P_string payload, P_string host, int32_t port, P_site at) {
    size_t length = P_text_length(payload);
    if (length > 65535) P_panic(at, "UDP datagram exceeds 65535 bytes");
    char *data = P_net_input(payload, true, at);
    char *name = P_net_input(host, false, at);
    paper_net_send(socket->socket, data, length, name, port, P_location(at));
    free(name);
    free(data);
}

static inline P_NetDatagram *P_net_receive(P_NetSocket *socket, int32_t limit, PaperDomain *home, P_site at) {
    if (limit <= 0 || limit > 65535) P_panic(at, "UDP receive limit must be between 1 and 65535 bytes");
    PaperNetPacket packet = {.data = P_allocate((size_t)limit, at)};
    paper_net_receive(socket->socket, &packet, (size_t)limit, P_location(at));
    P_NetDatagram *value = paper_domain_alloc(home, sizeof(*value), P_location(at));
    value->data = P_text(packet.data, packet.length, home, at);
    value->address = P_text(packet.address, strlen(packet.address), home, at);
    value->port = packet.port;
    free(packet.data);
    return value;
}

static inline PaperSequence *P_dns_list(PaperDnsList list, PaperDomain *home, P_site at) {
    PaperSequence *values = paper_sequence_new(home, list.length, sizeof(P_string), P_location(at));
    values->length = list.length;
    for (size_t i = 0; i < list.length; i++) {
        P_string value = P_text(list.items[i], strlen(list.items[i]), home, at);
        paper_buffer_write(values->buffer, paper_domain_of(values), i * sizeof(value), &value, sizeof(value), P_location(at));
    }
    paper_dns_free(list);
    return values;
}

static inline PaperSequence *P_dns_lookup(P_string host, int32_t family, PaperDomain *home, P_site at) {
    char *name = P_net_input(host, false, at);
    PaperDnsList list = paper_dns_lookup(name, family, P_location(at));
    free(name);
    return P_dns_list(list, home, at);
}

static inline P_string P_dns_reverse(P_string address, PaperDomain *home, P_site at) {
    char *numeric = P_net_input(address, false, at);
    char host[1025];
    paper_dns_reverse(numeric, host, sizeof(host), P_location(at));
    free(numeric);
    return P_text(host, strlen(host), home, at);
}

static inline PaperSequence *P_dns_resolve_ns(P_string host, PaperDomain *home, P_site at) {
    char *name = P_net_input(host, false, at);
    PaperDnsList list = paper_dns_resolve_ns(name, P_location(at));
    free(name);
    return P_dns_list(list, home, at);
}

#endif
