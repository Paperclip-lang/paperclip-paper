#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "paper_net.h"

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windns.h>
typedef SOCKET NativeSocket;
typedef int AddressLength;
#define INVALID_NATIVE INVALID_SOCKET
#define CLOSE_NATIVE closesocket
#define NET_ERROR() WSAGetLastError()
#define INTERRUPTED WSAEINTR
#define SHUT_WRITE SD_SEND
#define SEND_FLAGS 0
#else
#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <netdb.h>
#include <poll.h>
#include <resolv.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int NativeSocket;
typedef socklen_t AddressLength;
#define INVALID_NATIVE (-1)
#define CLOSE_NATIVE close
#define NET_ERROR() errno
#define INTERRUPTED EINTR
#define SHUT_WRITE SHUT_WR
#define SEND_FLAGS MSG_NOSIGNAL
#endif

struct PaperSocket {
    NativeSocket fd;
    int family;
    atomic_size_t references;
};

static _Noreturn void net_fail(const char *at, const char *operation, const char *message) {
    fprintf(stderr, "%s: runtime error: %s: %s\n", at, operation, message);
    exit(1);
}

static _Noreturn void native_fail(const char *at, const char *operation, int code) {
    char message[300];
#ifdef _WIN32
    int length = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                NULL, (DWORD)code, 0, message, sizeof(message), NULL);
    while (length > 0 && (message[length - 1] == '\r' || message[length - 1] == '\n')) message[--length] = 0;
    if (!length) snprintf(message, sizeof(message), "Windows error %d", code);
    net_fail(at, operation, message);
#else
    net_fail(at, operation, strerror_r(code, message, sizeof(message)));
#endif
}

static _Noreturn void address_fail(const char *at, const char *operation, int code) {
#ifdef _WIN32
    native_fail(at, operation, code);
#else
    if (code == EAI_SYSTEM) native_fail(at, operation, errno);
    net_fail(at, operation, gai_strerror(code));
#endif
}

#ifdef _WIN32
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static int startup_error;

static BOOL CALLBACK initialize(PINIT_ONCE ignored, PVOID parameter, PVOID *context) {
    (void)ignored;
    (void)parameter;
    (void)context;
    WSADATA data;
    startup_error = WSAStartup(MAKEWORD(2, 2), &data);
    return TRUE;
}

static void ensure_network(const char *at) {
    if (!InitOnceExecuteOnce(&once, initialize, NULL, NULL)) native_fail(at, "Winsock startup", GetLastError());
    if (startup_error) native_fail(at, "Winsock startup", startup_error);
}
#else
static void ensure_network(const char *at) { (void)at; }
#endif

static PaperSocket *own_socket(NativeSocket fd, int family, const char *at) {
    PaperSocket *socket = malloc(sizeof(*socket));
    if (!socket) {
        CLOSE_NATIVE(fd);
        net_fail(at, "socket", "out of memory");
    }
    socket->fd = fd;
    socket->family = family;
    atomic_init(&socket->references, 1);
    return socket;
}

void paper_net_retain(PaperSocket *socket) {
    atomic_fetch_add_explicit(&socket->references, 1, memory_order_relaxed);
}

void paper_net_release(PaperSocket *socket) {
    if (atomic_fetch_sub_explicit(&socket->references, 1, memory_order_acq_rel) == 1) {
        CLOSE_NATIVE(socket->fd);
        free(socket);
    }
}

static struct addrinfo *addresses(const char *host, const char *port, int family, int type,
                                   int flags, const char *operation, const char *at) {
    ensure_network(at);
    const struct addrinfo hints = {.ai_family = family, .ai_socktype = type, .ai_flags = flags};
    struct addrinfo *result = NULL;
    int error = getaddrinfo(host, port, &hints, &result);
    if (error) address_fail(at, operation, error);
    return result;
}

static void port_string(int port, char service[6], const char *at) {
    if (port < 0 || port > 65535) net_fail(at, "socket", "port must be between 0 and 65535");
    snprintf(service, 6, "%d", port);
}

static NativeSocket open_socket(const struct addrinfo *address) {
#ifdef _WIN32
    return WSASocketW(address->ai_family, address->ai_socktype, address->ai_protocol, NULL, 0,
                      WSA_FLAG_NO_HANDLE_INHERIT);
#else
    return socket(address->ai_family, address->ai_socktype | SOCK_CLOEXEC, address->ai_protocol);
#endif
}

static int connect_socket(NativeSocket socket, const struct sockaddr *address, AddressLength length) {
    int status = connect(socket, address, length);
#ifndef _WIN32
    // A signal can interrupt connect while the kernel continues the handshake.
    if (status && errno == EINTR) {
        struct pollfd ready = {socket, POLLOUT, 0};
        do status = poll(&ready, 1, -1);
        while (status < 0 && errno == EINTR);
        if (status < 0) return -1;
        int error;
        socklen_t size = sizeof(error);
        if (getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &size)) return -1;
        if (error) {
            errno = error;
            return -1;
        }
        status = 0;
    }
#endif
    return status;
}

PaperSocket *paper_net_open(const char *host, int port, int operation, const char *at) {
    const char *name = operation == PAPER_NET_CONNECT ? "net.connect" :
                       operation == PAPER_NET_LISTEN ? "net.listen" : "dgram.bind";
    char service[6];
    port_string(port, service, at);
    bool binding = operation != PAPER_NET_CONNECT;
    int type = operation == PAPER_NET_BIND ? SOCK_DGRAM : SOCK_STREAM;
    struct addrinfo *list = addresses(binding && !*host ? NULL : host, service, AF_UNSPEC, type,
                                      AI_NUMERICSERV | (binding ? AI_PASSIVE : 0), name, at);
    int last_error = 0;
    for (struct addrinfo *address = list; address; address = address->ai_next) {
        NativeSocket fd = open_socket(address);
        if (fd == INVALID_NATIVE) {
            last_error = NET_ERROR();
            continue;
        }
        AddressLength size = (AddressLength)address->ai_addrlen;
        int status = binding ? bind(fd, address->ai_addr, size) : connect_socket(fd, address->ai_addr, size);
        if (!status && operation == PAPER_NET_LISTEN) status = listen(fd, SOMAXCONN);
        if (!status) {
            int family = address->ai_family;
            freeaddrinfo(list);
            return own_socket(fd, family, at);
        }
        last_error = NET_ERROR();
        CLOSE_NATIVE(fd);
    }
    freeaddrinfo(list);
    if (last_error) native_fail(at, name, last_error);
    net_fail(at, name, "no usable address");
}

PaperSocket *paper_net_accept(PaperSocket *listener, const char *at) {
    NativeSocket fd;
    do {
#ifdef _WIN32
        fd = accept(listener->fd, NULL, NULL);
#else
        fd = accept4(listener->fd, NULL, NULL, SOCK_CLOEXEC);
#endif
    } while (fd == INVALID_NATIVE && NET_ERROR() == INTERRUPTED);
    if (fd == INVALID_NATIVE) native_fail(at, "net.accept", NET_ERROR());
#ifdef _WIN32
    if (!SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0)) {
        DWORD error = GetLastError();
        CLOSE_NATIVE(fd);
        native_fail(at, "net.accept", error);
    }
#endif
    return own_socket(fd, listener->family, at);
}

int paper_net_port(PaperSocket *socket, const char *at) {
    struct sockaddr_storage address;
    AddressLength size = sizeof(address);
    if (getsockname(socket->fd, (struct sockaddr *)&address, &size)) native_fail(at, "localPort", NET_ERROR());
    if (address.ss_family == AF_INET) return ntohs(((struct sockaddr_in *)&address)->sin_port);
    return ntohs(((struct sockaddr_in6 *)&address)->sin6_port);
}

void paper_net_shutdown(PaperSocket *socket, const char *at) {
    if (shutdown(socket->fd, SHUT_WRITE)) native_fail(at, "net.shutdown", NET_ERROR());
}

int paper_net_recv_some(PaperSocket *socket, char *data, size_t limit) {
    int count, chunk = limit > INT_MAX ? INT_MAX : (int)limit;
    do count = (int)recv(socket->fd, data, chunk, 0);
    while (count < 0 && NET_ERROR() == INTERRUPTED);
    return count;
}

int paper_net_send_some(PaperSocket *socket, const char *data, size_t limit) {
    int count, chunk = limit > INT_MAX ? INT_MAX : (int)limit;
    do count = (int)send(socket->fd, data, chunk, SEND_FLAGS);
    while (count < 0 && NET_ERROR() == INTERRUPTED);
    return count;
}

size_t paper_net_read(PaperSocket *socket, char *data, size_t limit, const char *at) {
    int count = paper_net_recv_some(socket, data, limit);
    if (count < 0) native_fail(at, "net.read", NET_ERROR());
    return (size_t)count;
}

void paper_net_write(PaperSocket *socket, const char *data, size_t length, const char *at) {
    while (length) {
        int count = paper_net_send_some(socket, data, length);
        if (count < 0) native_fail(at, "net.write", NET_ERROR());
        if (!count) net_fail(at, "net.write", "socket made no progress");
        data += count;
        length -= (size_t)count;
    }
}

void paper_net_send(PaperSocket *socket, const char *data, size_t length,
                    const char *host, int port, const char *at) {
    char service[6];
    port_string(port, service, at);
    struct addrinfo *list = addresses(host, service, socket->family, SOCK_DGRAM,
                                      AI_NUMERICSERV, "dgram.send", at);
    int error = 0;
    for (struct addrinfo *address = list; address; address = address->ai_next) {
        int count;
        do count = (int)sendto(socket->fd, data, (int)length, SEND_FLAGS, address->ai_addr,
                              (AddressLength)address->ai_addrlen);
        while (count < 0 && NET_ERROR() == INTERRUPTED);
        if (count >= 0) {
            freeaddrinfo(list);
            if ((size_t)count != length) net_fail(at, "dgram.send", "incomplete datagram");
            return;
        }
        error = NET_ERROR();
    }
    freeaddrinfo(list);
    if (error) native_fail(at, "dgram.send", error);
    net_fail(at, "dgram.send", "no usable address");
}

void paper_net_receive(PaperSocket *socket, PaperNetPacket *packet, size_t limit, const char *at) {
    struct sockaddr_storage address;
    AddressLength size;
    int count;
    do {
        size = sizeof(address);
#ifdef _WIN32
        count = recvfrom(socket->fd, packet->data, (int)limit, 0, (struct sockaddr *)&address, &size);
#else
        count = (int)recvfrom(socket->fd, packet->data, limit, MSG_TRUNC, (struct sockaddr *)&address, &size);
#endif
    } while (count < 0 && NET_ERROR() == INTERRUPTED);
    if (count < 0) {
        int error = NET_ERROR();
#ifdef _WIN32
        if (error == WSAEMSGSIZE) net_fail(at, "dgram.receive", "datagram exceeds receive limit");
#endif
        native_fail(at, "dgram.receive", error);
    }
    if ((size_t)count > limit) net_fail(at, "dgram.receive", "datagram exceeds receive limit");
    packet->length = (size_t)count;
    packet->port = address.ss_family == AF_INET ?
        ntohs(((struct sockaddr_in *)&address)->sin_port) : ntohs(((struct sockaddr_in6 *)&address)->sin6_port);
    int error = getnameinfo((struct sockaddr *)&address, size, packet->address, sizeof(packet->address),
                            NULL, 0, NI_NUMERICHOST);
    if (error) address_fail(at, "dgram.receive", error);
}

static void add_name(PaperDnsList *list, const char *name, const char *at) {
    for (size_t i = 0; i < list->length; i++) {
        if (!strcmp(list->items[i], name)) return;
    }
    if (list->length == list->capacity) {
        if (list->capacity > SIZE_MAX / 2 / sizeof(*list->items)) net_fail(at, "DNS", "too many results");
        size_t capacity = list->capacity ? list->capacity * 2 : 8;
        char **items = realloc(list->items, capacity * sizeof(*items));
        if (!items) net_fail(at, "DNS", "out of memory");
        list->items = items;
        list->capacity = capacity;
    }
    size_t size = strlen(name) + 1;
    char *copy = malloc(size);
    if (!copy) net_fail(at, "DNS", "out of memory");
    memcpy(copy, name, size);
    list->items[list->length++] = copy;
}

PaperDnsList paper_dns_lookup(const char *host, int family, const char *at) {
    int native_family = AF_UNSPEC;
    if (family == 4) native_family = AF_INET;
    else if (family == 6) native_family = AF_INET6;
    else if (family != 0) net_fail(at, "dns.lookup", "family must be 0, 4 or 6");
    struct addrinfo *list = addresses(host, NULL, native_family, SOCK_STREAM, 0, "dns.lookup", at);
    PaperDnsList result = {0};
    for (struct addrinfo *socket = list; socket; socket = socket->ai_next) {
        char address[1025];
        int error = getnameinfo(socket->ai_addr, (AddressLength)socket->ai_addrlen, address, sizeof(address),
                                NULL, 0, NI_NUMERICHOST);
        if (error) address_fail(at, "dns.lookup", error);
        add_name(&result, address, at);
    }
    freeaddrinfo(list);
    return result;
}

void paper_dns_reverse(const char *address, char *host, size_t limit, const char *at) {
    struct addrinfo *item = addresses(address, NULL, AF_UNSPEC, SOCK_STREAM, AI_NUMERICHOST, "dns.reverse", at);
    if (!item) net_fail(at, "dns.reverse", "address is missing");
    int error = getnameinfo(item->ai_addr, (AddressLength)item->ai_addrlen, host, (unsigned)limit,
                            NULL, 0, NI_NAMEREQD);
    freeaddrinfo(item);
    if (error) address_fail(at, "dns.reverse", error);
}

PaperDnsList paper_dns_resolve_ns(const char *host, const char *at) {
    PaperDnsList result = {0};
#ifdef _WIN32
    PDNS_RECORD records = NULL;
    DNS_STATUS error = DnsQuery_A(host, DNS_TYPE_NS, DNS_QUERY_STANDARD, NULL, &records, NULL);
    if (error == DNS_INFO_NO_RECORDS) return result;
    if (error) native_fail(at, "dns.resolveNs", error);
    // DnsQuery_A always returns ANSI records, even in a UNICODE build.
    for (PDNS_RECORDA record = (PDNS_RECORDA)records; record; record = record->pNext) {
        if (record->wType == DNS_TYPE_NS && record->Flags.S.Section == DnsSectionAnswer)
            add_name(&result, record->Data.NS.pNameHost, at);
    }
    if (records) DnsRecordListFree(records, DnsFreeRecordList);
#else
    struct __res_state state = {0};
    if (res_ninit(&state)) net_fail(at, "dns.resolveNs", "cannot initialize resolver");
    unsigned char answer[65536];
    int length = res_nquery(&state, host, ns_c_in, ns_t_ns, answer, sizeof(answer));
    int code = state.res_h_errno;
    res_nclose(&state);
    if (length < 0) {
        if (code != NO_DATA) net_fail(at, "dns.resolveNs", hstrerror(code));
        return result;
    }
    ns_msg message;
    if ((size_t)length > sizeof(answer) || ns_initparse(answer, length, &message) || ns_msg_getflag(message, ns_f_tc))
        net_fail(at, "dns.resolveNs", "invalid DNS response");
    for (int i = 0; i < ns_msg_count(message, ns_s_an); i++) {
        ns_rr record;
        if (ns_parserr(&message, ns_s_an, i, &record)) net_fail(at, "dns.resolveNs", "invalid DNS answer");
        if (ns_rr_type(record) != ns_t_ns || ns_rr_class(record) != ns_c_in) continue;
        char name[NS_MAXDNAME];
        int consumed = ns_name_uncompress(answer, answer + length, ns_rr_rdata(record), name, sizeof(name));
        if (consumed < 0 || consumed != ns_rr_rdlen(record)) net_fail(at, "dns.resolveNs", "invalid nameserver name");
        add_name(&result, name, at);
    }
#endif
    return result;
}

void paper_dns_free(PaperDnsList list) {
    for (size_t i = 0; i < list.length; i++) free(list.items[i]);
    free(list.items);
}
