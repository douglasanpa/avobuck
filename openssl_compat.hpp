#pragma once
// avobuck links one TLS library for both console families. The 8030 path needs
// TLS 1.2 + AES128-SHA; the DSR2161 generation offers only RC4-MD5 / DES over
// TLS 1.0. OpenSSL 3.x dropped RC4 from TLS entirely, so a single binary that
// serves both must link the private OpenSSL 1.0.2 (built with weak ciphers).
// These shims let console.hpp's 3.x-era calls compile unchanged on 1.0.2.
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/evp.h>

#if OPENSSL_VERSION_NUMBER < 0x10100000L
#ifndef TLS_client_method
#define TLS_client_method SSLv23_client_method
#endif
#ifndef RELAY_OPENSSL_COMPAT_PROTO
#define RELAY_OPENSSL_COMPAT_PROTO
// Map the 1.1.0+ version setters onto 1.0.2's SSL_OP_NO_* option flags.
inline int SSL_CTX_set_min_proto_version(SSL_CTX* c, int v) {
    long o = SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3;
    if (v >= TLS1_1_VERSION) o |= SSL_OP_NO_TLSv1;
    if (v >= TLS1_2_VERSION) o |= SSL_OP_NO_TLSv1_1;
    SSL_CTX_set_options(c, o);
    return 1;
}
inline int SSL_CTX_set_max_proto_version(SSL_CTX* c, int v) {
    long o = 0;
    if (v < TLS1_2_VERSION) o |= SSL_OP_NO_TLSv1_2;
    if (v < TLS1_1_VERSION) o |= SSL_OP_NO_TLSv1_1;
    SSL_CTX_set_options(c, o);
    return 1;
}
// get0 semantics: a borrowed pointer valid for the session lifetime. 1.0.2's
// SSL_get_peer_certificate returns an owned reference; the session keeps its
// own, so dropping ours leaves a valid borrowed pointer.
inline X509* SSL_get0_peer_certificate(const SSL* s) {
    X509* c = SSL_get_peer_certificate(s);
    if (c) X509_free(c);
    return c;
}
#endif
#endif

// One-time OpenSSL init. Pre-1.1.0 (the private legacy build) MUST be initialised
// explicitly before cipher strings like "RC4-MD5" and the EVP digests resolve,
// otherwise SSL_CTX_set_cipher_list fails as if RC4/DES were absent. On Linux the
// system OpenSSL is 3.x and auto-initialises, so this never bit there; on the
// fully-static Windows build nothing else calls it (curl uses SChannel). 1.1.0+
// auto-initialises, so this is a no-op. Call it before creating any SSL_CTX.
inline void relay_openssl_init() {
#if OPENSSL_VERSION_NUMBER < 0x10100000L
    static const bool once =
        (SSL_library_init(), SSL_load_error_strings(), OpenSSL_add_all_algorithms(), true);
    (void)once;
#endif
}
