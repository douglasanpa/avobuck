#pragma once
// Self-service identity generation for the DSR2161-class appliances.
//
// Nothing secret ships with avobuck: on first use the client MINTS its own
// certificates, exactly the kinds DSView would, and the appliance accepts them
// because this firmware authenticates on the certificate *identity* (subject),
// not on any real CA secret. Three identities, all md5WithRSA to match the 2005
// firmware's expectations:
//
//   client   RSA-2048  self-signed  CN=Relay
//              -> the video/KVM (AVSP) client identity (certs/client.{crt,key})
//   system   RSA-1024  self-signed  O=Avocent Corp., OU=DSView, CN=System  (CA:TRUE)
//              -> the DSView "System" management identity (certs/system.{crt,key})
//   appliance RSA-1024 signed by system  CN=<appliance IP>  (chain: System->Appliance)
//              -> generated per appliance during ADSAP2 enrollment only
//
// The appliance ignores certificate validity dates (it has no clock), so we use a
// wide window. See HANDOFF-2161-CERT.md (dev tree) for the reverse-engineering.

#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#if OPENSSL_VERSION_NUMBER < 0x10100000L
// 1.0.2 spellings for the notBefore/notAfter accessors used below.
#define X509_getm_notBefore X509_get_notBefore
#define X509_getm_notAfter  X509_get_notAfter
#endif

namespace ident {

using std::string;
struct Error : std::runtime_error { using std::runtime_error::runtime_error; };

// --- tiny RAII so a throw never leaks OpenSSL objects ---------------------
struct PKeyDel { void operator()(EVP_PKEY* p) const { if (p) EVP_PKEY_free(p); } };
struct X509Del { void operator()(X509* p)     const { if (p) X509_free(p); } };
using PKey = std::unique_ptr<EVP_PKEY, PKeyDel>;
using Cert = std::unique_ptr<X509, X509Del>;

// One generated identity, ready to persist or hand to enrollment.
struct Identity {
    Cert cert;
    PKey key;
};

inline PKey generate_rsa(int bits) {
    std::unique_ptr<BIGNUM, void(*)(BIGNUM*)> e(BN_new(), BN_free);
    std::unique_ptr<RSA, void(*)(RSA*)> rsa(RSA_new(), RSA_free);
    if (!e || !rsa || BN_set_word(e.get(), RSA_F4) != 1 ||
        RSA_generate_key_ex(rsa.get(), bits, e.get(), nullptr) != 1)
        throw Error("RSA key generation failed");
    PKey pk(EVP_PKEY_new());
    if (!pk || EVP_PKEY_assign_RSA(pk.get(), rsa.get()) != 1)
        throw Error("EVP_PKEY assignment failed");
    rsa.release();                        // ownership moved into pk
    return pk;
}

// subject/issuer are given as {field,value} pairs, e.g. {{"CN","Relay"}}.
using Name = std::vector<std::pair<string, string>>;

inline void fill_name(X509_NAME* n, const Name& fields) {
    for (const auto& f : fields)
        if (X509_NAME_add_entry_by_txt(n, f.first.c_str(), MBSTRING_ASC,
                reinterpret_cast<const unsigned char*>(f.second.c_str()), -1, -1, 0) != 1)
            throw Error("building X509 name failed (" + f.first + ")");
}

inline void add_ext(X509* subj, X509* issuer, int nid, const char* value) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer, subj, nullptr, nullptr, 0);
    X509_EXTENSION* ex = X509V3_EXT_conf_nid(nullptr, &ctx, nid, const_cast<char*>(value));
    if (!ex) throw Error("extension build failed");
    X509_add_ext(subj, ex, -1);
    X509_EXTENSION_free(ex);
}

// Core: build + sign a certificate.
//   subject   the cert's subject name
//   key       the subject's public key (and, when self-signed, its signer)
//   issuer    issuer name; empty => self-signed (issuer = subject)
//   signer    private key that signs; null => sign with `key` (self-signed)
//   ca        set basicConstraints CA:TRUE + SKI/AKI (for the System identity)
inline Cert make_cert(const Name& subject, EVP_PKEY* key, long serial, int days,
                      const Name& issuer = {}, EVP_PKEY* signer = nullptr, bool ca = false) {
    Cert x(X509_new());
    if (!x) throw Error("X509_new failed");
    X509_set_version(x.get(), 2);                               // v3
    ASN1_INTEGER_set(X509_get_serialNumber(x.get()), serial);
    X509_gmtime_adj(X509_getm_notBefore(x.get()), 0);
    X509_gmtime_adj(X509_getm_notAfter(x.get()), (long)days * 86400);
    X509_set_pubkey(x.get(), key);

    fill_name(X509_get_subject_name(x.get()), subject);
    X509_NAME* iss = X509_get_issuer_name(x.get());
    fill_name(iss, issuer.empty() ? subject : issuer);

    if (ca) {
        add_ext(x.get(), x.get(), NID_basic_constraints, "critical,CA:TRUE");
        add_ext(x.get(), x.get(), NID_subject_key_identifier, "hash");
        add_ext(x.get(), x.get(), NID_authority_key_identifier, "keyid:always");
    }
    if (X509_sign(x.get(), signer ? signer : key, EVP_md5()) == 0)
        throw Error("certificate signing failed");
    return x;
}

inline long now_serial() { return (long)(time(nullptr)); }

// The three identities -----------------------------------------------------

inline Identity make_client() {                 // CN=Relay, self-signed, RSA-2048
    PKey k = generate_rsa(2048);
    Cert c = make_cert({{"CN", "Relay"}}, k.get(), now_serial(), 365 * 25);
    return {std::move(c), std::move(k)};
}

inline Name dsview_system_name() {
    return {{"C", "US"}, {"ST", "Alabama"}, {"L", "Huntsville"},
            {"O", "Avocent Corp."}, {"OU", "DSView"}, {"CN", "System"}};
}

inline Identity make_system() {                 // DSView System CA, self-signed, RSA-1024
    PKey k = generate_rsa(1024);
    Cert c = make_cert(dsview_system_name(), k.get(), now_serial(), 365 * 25, {}, nullptr, true);
    return {std::move(c), std::move(k)};
}

// Appliance identity: CN=<ip>, issuer=System, SIGNED BY the system key (chains
// System->Appliance). Used only during ADSAP2 enrollment.
inline Identity make_appliance(const string& ip, EVP_PKEY* system_key) {
    PKey k = generate_rsa(1024);
    Name subj = dsview_system_name();
    subj.back() = {"CN", ip};                   // replace CN=System with CN=<ip>
    Cert c = make_cert(subj, k.get(), now_serial(), 365 * 25, dsview_system_name(), system_key);
    return {std::move(c), std::move(k)};
}

// --- persistence ----------------------------------------------------------
inline void write_pem(const Identity& id, const string& crt_path, const string& key_path) {
    std::unique_ptr<BIO, int(*)(BIO*)> cb(BIO_new_file(crt_path.c_str(), "w"), BIO_free);
    std::unique_ptr<BIO, int(*)(BIO*)> kb(BIO_new_file(key_path.c_str(), "w"), BIO_free);
    if (!cb || !kb) throw Error("cannot open identity files for writing");
    if (PEM_write_bio_X509(cb.get(), id.cert.get()) != 1 ||
        PEM_write_bio_PrivateKey(kb.get(), id.key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
        throw Error("writing identity PEM failed");
}

inline string to_der(X509* c) {
    int n = i2d_X509(c, nullptr);
    if (n <= 0) throw Error("cert DER encode failed");
    string out(n, 0);
    unsigned char* p = reinterpret_cast<unsigned char*>(&out[0]);
    i2d_X509(c, &p);
    return out;
}

inline string key_to_pkcs8_der(EVP_PKEY* k) {
    std::unique_ptr<PKCS8_PRIV_KEY_INFO, void(*)(PKCS8_PRIV_KEY_INFO*)>
        p8(EVP_PKEY2PKCS8(k), PKCS8_PRIV_KEY_INFO_free);
    if (!p8) throw Error("PKCS8 convert failed");
    int n = i2d_PKCS8_PRIV_KEY_INFO(p8.get(), nullptr);
    if (n <= 0) throw Error("PKCS8 DER encode failed");
    string out(n, 0);
    unsigned char* p = reinterpret_cast<unsigned char*>(&out[0]);
    i2d_PKCS8_PRIV_KEY_INFO(p8.get(), &p);
    return out;
}

} // namespace ident
