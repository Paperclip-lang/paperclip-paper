#include "paper_tls.h"

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#endif

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <stdio.h>
#include <stdlib.h>

struct PaperTls {
    SSL *session;
    BIO_METHOD *socket_method;
};

static int bio_read(BIO *bio, char *data, size_t limit, size_t *read) {
    int count = paper_net_recv_some(BIO_get_data(bio), data, limit);
    *read = count > 0 ? (size_t)count : 0;
    return count > 0;
}

static int bio_write(BIO *bio, const char *data, size_t length, size_t *written) {
    int count = paper_net_send_some(BIO_get_data(bio), data, length);
    *written = count > 0 ? (size_t)count : 0;
    return count > 0;
}

static long bio_control(BIO *bio, int command, long number, void *data) {
    (void)bio;
    (void)number;
    (void)data;
    return command == BIO_CTRL_FLUSH;
}

static BIO_METHOD *socket_bio_method(void) {
    BIO_METHOD *method = BIO_meth_new(BIO_TYPE_SOURCE_SINK, "Paper TCP");
    if (method && BIO_meth_set_read_ex(method, bio_read) && BIO_meth_set_write_ex(method, bio_write) &&
        BIO_meth_set_ctrl(method, bio_control)) return method;
    BIO_meth_free(method);
    return NULL;
}

#ifdef _WIN32
static bool system_roots(SSL_CTX *context) {
    HCERTSTORE roots = CertOpenSystemStoreW(0, L"ROOT");
    if (!roots) return false;
    X509_STORE *store = SSL_CTX_get_cert_store(context);
    PCCERT_CONTEXT entry = NULL;
    bool loaded = false;
    while ((entry = CertEnumCertificatesInStore(roots, entry)) != NULL) {
        const unsigned char *der = entry->pbCertEncoded;
        X509 *certificate = d2i_X509(NULL, &der, entry->cbCertEncoded);
        if (certificate) {
            if (X509_STORE_add_cert(store, certificate)) loaded = true;
            X509_free(certificate);
        }
        ERR_clear_error();
    }
    CertCloseStore(roots, 0);
    return loaded;
}
#endif

static bool trust_roots(SSL_CTX *context) {
    const char *file = getenv("SSL_CERT_FILE");
    if (file && *file) return SSL_CTX_load_verify_file(context, file) == 1;
#ifdef _WIN32
    return system_roots(context);
#else
    return SSL_CTX_set_default_verify_paths(context) == 1;
#endif
}

static bool verify_identity(SSL *session, const char *host) {
    ASN1_OCTET_STRING *address = a2i_IPADDRESS(host);
    if (address) {
        ASN1_OCTET_STRING_free(address);
        return X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(session), host) == 1;
    }
    ERR_clear_error();
    SSL_set_hostflags(session, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    return SSL_set1_host(session, host) == 1 && SSL_set_tlsext_host_name(session, host) == 1;
}

PaperTls *paper_tls_connect(PaperSocket *socket, const char *host, const char **error) {
    *error = "could not initialize HTTPS TLS session";
    SSL_CTX *context = SSL_CTX_new(TLS_client_method());
    if (!context) return NULL;
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, NULL);
    if (!SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION) || !trust_roots(context)) {
        *error = "could not load HTTPS trust roots or configure TLS";
        SSL_CTX_free(context);
        return NULL;
    }
    SSL *session = SSL_new(context);
    SSL_CTX_free(context);
    BIO_METHOD *method = socket_bio_method();
    BIO *bio = method ? BIO_new(method) : NULL;
    if (session && bio && verify_identity(session, host)) {
        BIO_set_data(bio, socket);
        BIO_set_init(bio, 1);
        SSL_set_bio(session, bio, bio);
        bio = NULL;
        ERR_clear_error();
        if (SSL_connect(session) == 1) {
            PaperTls *tls = malloc(sizeof(*tls));
            if (tls) {
                *tls = (PaperTls){session, method};
                *error = NULL;
                return tls;
            }
            *error = "out of memory";
        } else {
            long status = SSL_get_verify_result(session);
            *error = status == X509_V_OK ? "HTTPS TLS handshake failed" : X509_verify_cert_error_string(status);
        }
    }
    BIO_free(bio);
    SSL_free(session);
    BIO_meth_free(method);
    return NULL;
}

static _Noreturn void tls_error(const char *at, const char *operation) {
    unsigned long error = ERR_peek_last_error();
    char message[256] = "connection closed or socket I/O failed";
    if (error) ERR_error_string_n(error, message, sizeof(message));
    fprintf(stderr, "%s: runtime error: HTTPS %s: %s\n", at, operation, message);
    exit(1);
}

size_t paper_tls_read(PaperTls *tls, char *data, size_t limit, const char *at) {
    size_t read = 0;
    ERR_clear_error();
    int status = SSL_read_ex(tls->session, data, limit, &read);
    if (status == 1) return read;
    if (SSL_get_error(tls->session, status) == SSL_ERROR_ZERO_RETURN) return 0;
    tls_error(at, "read");
}

void paper_tls_write(PaperTls *tls, const char *data, size_t length, const char *at) {
    while (length) {
        size_t written = 0;
        ERR_clear_error();
        if (SSL_write_ex(tls->session, data, length, &written) != 1 || !written) tls_error(at, "write");
        data += written;
        length -= written;
    }
}

void paper_tls_close(PaperTls *tls) {
    ERR_clear_error();
    SSL_shutdown(tls->session);
    SSL_free(tls->session);
    BIO_meth_free(tls->socket_method);
    free(tls);
}
