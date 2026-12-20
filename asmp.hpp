#pragma once
// ASMP (Avocent Switch Management Protocol) client for the DSR2161-class appliance.
//
// ASMP is the management channel on the legacy (no-web) DSR line — the equivalent of
// the 8030's HTTPS/kvm.cgi layer. Transport on TCP 3211:
//   plaintext connect -> VERSION_REQUEST(cmd 49) -> SESSION_SETUP(cmd 48, SSL) ->
//   upgrade the SAME socket to legacy RC4-MD5 TLS with the enrolled client cert ->
//   LOGIN(cmd 1, Admin/blank) -> SNMP-style GET(16)/GETNEXT(17)/SET(18) over TLS.
// Payloads are Avocent's AIDP varbinds (OID element [06] + typed value element).
// Proven live against firmware 3.0.1.0 (see HANDOFF.md "Management surface").
//
// Sockets are opened exactly like console.hpp / legacy_console.hpp: libcurl makes the
// connection (CONNECT_ONLY) and owns the fd, so DNS/connect/timeouts/WSAStartup are
// curl's job and this one file compiles and runs unchanged on Linux and Windows.
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#endif
#include <curl/curl.h>
#include "openssl_compat.hpp"   // relay_openssl_init() + 1.0.2 shims
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if OPENSSL_VERSION_NUMBER < 0x10100000L
#ifndef TLS_client_method
#define TLS_client_method SSLv23_client_method
#endif
#endif

namespace dsr {
using std::string;
using AsmpClock = std::chrono::steady_clock;

#if OPENSSL_VERSION_NUMBER < 0x10100000L
static constexpr const char* ASMP_CIPHERS = "RC4-MD5:DES-CBC3-SHA:DES-CBC-SHA";
#else
static constexpr const char* ASMP_CIPHERS = "RC4-MD5:DES-CBC3-SHA:DES-CBC-SHA:@SECLEVEL=0";
#endif

// A decoded AIDP varbind. tag 2 = integer, 64 = IpAddress, 4 = UTF8/octet string.
struct Varbind {
    string   oid;
    uint8_t  tag = 0;
    string   value;
    bool is_int() const { return tag == 2; }
    bool is_ip()  const { return tag == 64; }
    long as_int() const { long n = 0; for (unsigned char c : value) n = (n << 8) | c; return n; }
    string as_ip() const {
        if (value.size() != 4) return "";
        char b[20];
        std::snprintf(b, sizeof b, "%u.%u.%u.%u",
                      (uint8_t)value[0], (uint8_t)value[1], (uint8_t)value[2], (uint8_t)value[3]);
        return b;
    }
    const string& str() const { return value; }   // raw octets (UTF-8 for tag 4)
};

class AsmpClient {
    enum { SOH = 0x01, FIELD_TERM = 0xFF, TERM = 0x0D };
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> transport_{nullptr, curl_easy_cleanup};
    SSL_CTX* ctx_ = nullptr;
    SSL*     ssl_ = nullptr;
    curl_socket_t fd_ = CURL_SOCKET_BAD;
    std::atomic<bool>& stop_;
    string   user_;
    uint16_t seq_ = 1;

    bool ready(bool writing, int ms) {
        if (stop_) throw std::runtime_error("Closed");
        fd_set set; FD_ZERO(&set); FD_SET(fd_, &set);
        timeval tv{ ms / 1000, (ms % 1000) * 1000 };
        int n = select(int(fd_ + 1), writing ? nullptr : &set, writing ? &set : nullptr, nullptr, &tv);
        if (n < 0) throw std::runtime_error("ASMP socket error");
        return n > 0;
    }
    void io(unsigned char* p, size_t size, bool writing, int seconds) {
        auto limit = AsmpClock::now() + std::chrono::seconds(seconds);
        while (size) {
            if (stop_) throw std::runtime_error("Closed");
            if (AsmpClock::now() >= limit) throw std::runtime_error("ASMP timed out");
            if (!ssl_) {
                if (!ready(writing, 150)) continue;
                int n = writing ? ::send(fd_, (const char*)p, int(size), 0)
                                : ::recv(fd_, (char*)p, int(size), 0);
                if (n <= 0) throw std::runtime_error("ASMP connection closed");
                p += n; size -= size_t(n);
            } else {
                ERR_clear_error();
                int n = writing ? SSL_write(ssl_, p, int(size)) : SSL_read(ssl_, p, int(size));
                if (n > 0) { p += n; size -= size_t(n); continue; }
                int e = SSL_get_error(ssl_, n);
                if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE)
                    throw std::runtime_error("ASMP TLS closed");
                if (!ready(e == SSL_ERROR_WANT_WRITE, 150)) continue;
            }
        }
    }

    // ---- framing ----
    static void put16(string& s, uint16_t v) { s.push_back(char(v >> 8)); s.push_back(char(v)); }
    static void put32(string& s, uint32_t v) {
        s.push_back(char(v >> 24)); s.push_back(char(v >> 16));
        s.push_back(char(v >> 8));  s.push_back(char(v));
    }
    string frame(uint8_t cmd, const std::vector<std::pair<uint8_t, string>>& fields) {
        string data;
        for (auto& f : fields) {
            data.push_back(char(f.first));
            put16(data, uint16_t(f.second.size()));
            data += f.second;
        }
        data.push_back(char(FIELD_TERM));
        string m;
        m.push_back(char(SOH)); m += "ASMP";
        put16(m, seq_++);
        m.push_back(char(cmd));
        put32(m, uint32_t(data.size()));
        m += data;
        m.push_back(char(TERM));
        return m;
    }
    struct Reply { uint8_t cmd = 0; uint16_t seq = 0; std::vector<std::pair<uint8_t, string>> fields; };
    string readn(size_t n) { string b(n, '\0'); io((unsigned char*)&b[0], n, false, 8); return b; }
    Reply recv_reply() {
        string hdr = readn(12);
        if ((uint8_t)hdr[0] != SOH || hdr.compare(1, 4, "ASMP") != 0)
            throw std::runtime_error("Bad ASMP header");
        Reply r;
        r.seq = (uint16_t((uint8_t)hdr[5]) << 8) | (uint8_t)hdr[6];
        r.cmd = (uint8_t)hdr[7];
        uint32_t dlen = (uint32_t((uint8_t)hdr[8]) << 24) | (uint32_t((uint8_t)hdr[9]) << 16)
                      | (uint32_t((uint8_t)hdr[10]) << 8) | (uint8_t)hdr[11];
        string body = readn(dlen + 1);   // data + terminator
        size_t i = 0;
        while (i < dlen && (uint8_t)body[i] != FIELD_TERM) {
            uint8_t fid = (uint8_t)body[i];
            uint16_t ln = (uint16_t((uint8_t)body[i + 1]) << 8) | (uint8_t)body[i + 2];
            r.fields.push_back({ fid, body.substr(i + 3, ln) });
            i += 3 + ln;
        }
        return r;
    }
    void send_frame(const string& m) { string c = m; io((unsigned char*)&c[0], c.size(), true, 6); }
    static string field(const Reply& r, uint8_t id) {
        for (auto& f : r.fields) if (f.first == id) return f.second;
        return "";
    }
    static string status_hex(const Reply& r) {
        string s = field(r, 1), o;
        char b[4]; for (unsigned char c : s) { std::snprintf(b, 4, "%02x", c); o += b; }
        return o;
    }

    // ---- AIDP varbind encode/decode ----
    static std::vector<uint32_t> parse_oid(const string& dotted) {
        std::vector<uint32_t> o; size_t i = 0;
        while (i < dotted.size()) {
            size_t j = dotted.find('.', i);
            o.push_back((uint32_t)strtoul(dotted.substr(i, j == string::npos ? string::npos : j - i).c_str(), nullptr, 10));
            if (j == string::npos) break;
            i = j + 1;
        }
        return o;
    }
    static string varbind(const string& oid, uint8_t vtag, const string& val) {
        string vb; auto o = parse_oid(oid);
        vb.push_back(char(6)); put16(vb, uint16_t(o.size() * 4));
        for (uint32_t s : o) put32(vb, s);
        vb.push_back(char(vtag)); put16(vb, uint16_t(val.size())); vb += val;
        return vb;
    }
    static bool decode(const string& vb, Varbind& out) {
        if (vb.size() < 3 || (uint8_t)vb[0] != 6) return false;
        uint16_t olen = (uint16_t((uint8_t)vb[1]) << 8) | (uint8_t)vb[2];
        size_t i = 3; string dotted;
        for (size_t k = 0; k + 4 <= olen; k += 4) {
            uint32_t s = (uint32_t((uint8_t)vb[i + k]) << 24) | (uint32_t((uint8_t)vb[i + k + 1]) << 16)
                       | (uint32_t((uint8_t)vb[i + k + 2]) << 8) | (uint8_t)vb[i + k + 3];
            dotted += (dotted.empty() ? "" : ".") + std::to_string(s);
        }
        i += olen;
        if (i + 3 > vb.size()) return false;
        out.oid = dotted;
        out.tag = (uint8_t)vb[i];
        uint16_t vl = (uint16_t((uint8_t)vb[i + 1]) << 8) | (uint8_t)vb[i + 2];
        out.value = vb.substr(i + 3, vl);
        return true;
    }
    static string spki_pin(X509* cert) {
        unsigned char* der = nullptr;
        int n = cert ? i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der) : 0;
        if (n <= 0) throw std::runtime_error("Missing appliance key");
        unsigned char digest[32], out[45]; unsigned len = 0;
        bool ok = EVP_Digest(der, n, digest, &len, EVP_sha256(), nullptr) == 1;
        OPENSSL_free(der);
        if (!ok || len != 32 || EVP_EncodeBlock(out, digest, 32) != 44)
            throw std::runtime_error("Appliance key digest failed");
        return "sha256//" + string((char*)out);
    }

public:
    string key;   // appliance SPKI pin observed during the handshake
    AsmpClient(const AsmpClient&) = delete;
    AsmpClient& operator=(const AsmpClient&) = delete;
    ~AsmpClient() {
        if (ssl_) { SSL_shutdown(ssl_); SSL_free(ssl_); }
        if (ctx_) SSL_CTX_free(ctx_);   // curl owns/closes the socket
    }

    AsmpClient(const string& host, const string& cert, const string& keyfile,
               const string& user, const string& password, const string& pin,
               std::atomic<bool>& cancelled)
        : stop_(cancelled), user_(user) {
        relay_openssl_init();
        if (!std::regex_match(host, std::regex("[A-Za-z0-9.-]+")))
            throw std::runtime_error("Invalid switch address");

        transport_.reset(curl_easy_init());
        CURL* c = transport_.get();
        if (!c) throw std::runtime_error("ASMP transport init failed");
        string url = string("http://") + host + ":3211/";   // CONNECT_ONLY: scheme unused
        curl_easy_setopt(c, CURLOPT_URL, url.c_str());
        curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 1L);
        curl_easy_setopt(c, CURLOPT_PROXY, "");
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(c, CURLOPT_TCP_NODELAY, 1L);
        if (curl_easy_perform(c) != CURLE_OK ||
            curl_easy_getinfo(c, CURLINFO_ACTIVESOCKET, &fd_) != CURLE_OK || fd_ == CURL_SOCKET_BAD)
            throw std::runtime_error("Cannot reach the appliance management service (3211)");
#ifndef _WIN32
        if (fd_ >= FD_SETSIZE) throw std::runtime_error("Socket limit");
#endif
        // 1. VERSION_REQUEST (plaintext): client version "3.0" in field 1.
        send_frame(frame(49, { {1, "3.0"} }));
        (void)recv_reply();
        // 2. SESSION_SETUP (plaintext): conn_type SSL(1) as a 2-byte short in field 1.
        send_frame(frame(48, { {1, string("\x00\x01", 2)} }));
        (void)recv_reply();

        // 3. TLS upgrade on the same fd (legacy RC4, client cert).
        ctx_ = SSL_CTX_new(TLS_client_method());
        if (!ctx_ || SSL_CTX_set_cipher_list(ctx_, ASMP_CIPHERS) != 1)
            throw std::runtime_error("This OpenSSL lacks RC4/DES; build the private legacy OpenSSL");
        SSL_CTX_set_options(ctx_, SSL_OP_NO_TLSv1_1 | SSL_OP_NO_TLSv1_2);
        SSL_CTX_set_verify(ctx_, SSL_VERIFY_NONE, nullptr);
        if (!cert.empty() &&
            (SSL_CTX_use_certificate_file(ctx_, cert.c_str(), SSL_FILETYPE_PEM) != 1 ||
             SSL_CTX_use_PrivateKey_file(ctx_, keyfile.c_str(), SSL_FILETYPE_PEM) != 1 ||
             SSL_CTX_check_private_key(ctx_) != 1))
            throw std::runtime_error("Enrolled client certificate/key invalid");
        ssl_ = SSL_new(ctx_);
        if (!ssl_ || SSL_set_fd(ssl_, int(fd_)) != 1) throw std::runtime_error("ASMP TLS setup failed");
        auto until = AsmpClock::now() + std::chrono::seconds(10);
        for (;;) {
            ERR_clear_error();
            int n = SSL_connect(ssl_);
            if (n == 1) break;
            int e = SSL_get_error(ssl_, n);
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE)
                throw std::runtime_error("ASMP TLS negotiation failed");
            if (AsmpClock::now() >= until) throw std::runtime_error("ASMP timed out");
            ready(e == SSL_ERROR_WANT_WRITE, 150);
        }
        X509* peer = SSL_get_peer_certificate(ssl_);
        key = spki_pin(peer);
        if (peer) X509_free(peer);
        if (!pin.empty() && pin != key) throw std::runtime_error("Appliance key changed");

        // 4. LOGIN over TLS (field 1 = user, field 2 = password).
        send_frame(frame(1, { {1, user}, {2, password} }));
        Reply lr = recv_reply();
        string st = status_hex(lr);
        if (st != "0000")
            throw std::runtime_error(st == "0103" ? "Appliance rejected the credentials"
                                                  : "ASMP login failed (status " + st + ")");
    }

    // Walk every varbind under base_oid (GETNEXT loop). Safe cap of 4096 rows.
    std::vector<Varbind> walk(const string& base) {
        std::vector<Varbind> out;
        string cur = base;
        for (int guard = 0; guard < 4096; ++guard) {
            send_frame(frame(17, { {1, varbind(cur, 5, "")}, {2, user_} }));
            Reply r = recv_reply();
            if (status_hex(r) != "0000") break;
            string rvb = field(r, 3);
            if (rvb.empty()) break;
            Varbind v;
            if (!decode(rvb, v)) break;
            if (v.oid.compare(0, base.size(), base) != 0) break;   // left the subtree
            out.push_back(v);
            cur = v.oid;
        }
        return out;
    }

    void set_str(const string& oid, const string& v) {
        send_frame(frame(18, { {1, varbind(oid, 4, v)}, {2, user_} }));
        Reply r = recv_reply();
        if (status_hex(r) != "0000") throw std::runtime_error("ASMP set failed (status " + status_hex(r) + ")");
    }
    void set_int(const string& oid, uint32_t n) {
        string v; put32(v, n);
        send_frame(frame(18, { {1, varbind(oid, 2, v)}, {2, user_} }));
        Reply r = recv_reply();
        if (status_hex(r) != "0000") throw std::runtime_error("ASMP set failed (status " + status_hex(r) + ")");
    }
};

} // namespace dsr
