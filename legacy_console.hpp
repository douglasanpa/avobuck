#pragma once
// DSR2161-class (legacy / no-web) console path, proven against firmware 3.0.1.0.
//
// Unlike the 8030 (APCP on 2068, ticket from a JNLP launch link), the 2161 uses
// Avocent's older AVSP:
//   * control/login channel: TLS to 2068 (legacy RC4-MD5) with the enrolled
//     client certificate; a 216-byte "BEEF" login frame carries username +
//     password + physical port. Reply type 0x8300, status byte 0 = success,
//     and a per-session appliance random.
//   * video channel: plaintext TCP to 8192; a 16-byte bind frame echoes the
//     client + appliance randoms (reply type 0x0084, status 0).
// After that the control commands, keyboard/mouse packets and the de-ad-be-ef
// video payloads are byte-identical to the 8030 path, so Dvc, Accumulator and
// Input are all reused unchanged and frames land in the same Picture buffer.
// Sockets are opened exactly like the 8030 path (console.hpp): libcurl makes the
// connection (CONNECT_ONLY) and owns the socket — so DNS, connect, timeouts and
// WSAStartup on Windows are curl's problem, not ours — and we do select/send/recv
// or OpenSSL on the handed-back CURLINFO_ACTIVESOCKET. No raw getaddrinfo/socket
// /close, so the one file compiles and runs unchanged on Linux and Windows.
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#endif
#include <curl/curl.h>
#include "controls.hpp"
#include "identity.hpp"         // self-service client/system certificate generation
#include "openssl_compat.hpp"   // relay_openssl_init() + 1.0.2 shims
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <chrono>
#include <cstring>
#include <mutex>
#include <regex>
#include <string>
#include <thread>

#if OPENSSL_VERSION_NUMBER < 0x10100000L
#ifndef TLS_client_method
#define TLS_client_method SSLv23_client_method
#endif
#define RELAY_LEGACY_CIPHERS "RC4-MD5:DES-CBC3-SHA:DES-CBC-SHA"
#else
#define RELAY_LEGACY_CIPHERS "RC4-MD5:DES-CBC3-SHA:DES-CBC-SHA:@SECLEVEL=0"
#endif

namespace dsr {
using std::string;
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;

struct LegacyConfig {
    string pin;               // sha256//... of the switch public key (required)
    string user="Admin";      // appliance account; Admin/blank on a reset unit
    string password;
    string cert, key;         // enrolled client certificate + key (PEM paths)
    unsigned port=1;          // physical appliance port (1..N)
    unsigned cascade=0;       // cascade channel, 0 for a direct port
    unsigned accumulate=1;    // frame-overlay depth (1 = off)
    Accumulator::Mode blend=Accumulator::Add;
    unsigned refresh_ms=0;    // 0 = auto: when accumulate>1, refresh ~every 250ms
};

namespace fs = std::filesystem;
// Where a legacy host's enrolled client certificate/key live. Portable layout
// first: a certs/ folder in the current working directory (next to the launched
// binary), per-host subfolder winning over a shared default; then the per-user
// config dir. Shared by detect() and the viewer so both find the same cert.
// The per-user config root (…/avobuck), platform-appropriate, or empty if unknown.
inline fs::path legacy_user_root() {
#ifdef _WIN32
    auto p = _wgetenv(L"LOCALAPPDATA");
    return (p && *p) ? fs::path(p) / "Avobuck" : fs::path();
#else
    const char* x = std::getenv("XDG_CONFIG_HOME");
    const char* h = std::getenv("HOME");
    return (x && *x) ? fs::path(x) / "avobuck"
         : (h && *h) ? fs::path(h) / ".config" / "avobuck" : fs::path();
#endif
}

// Resolve a named identity (<base>.crt/.key) for a host. Portable layout first — a
// certs/ folder next to the launched binary, per-host subfolder winning over a
// shared default — then the per-user config dir. Returns {crt,key} paths, or empty.
//   base "client" = the per-appliance enrolled video/KVM cert (TLS to 2068/8192).
//   base "system" = the DSView "System" identity for ASMP management (TLS to 3211);
//                   shared across appliances, so it usually lives in certs/ root.
inline std::pair<string, string> legacy_identity(const string& host, const char* base) {
    std::error_code ec;
    std::vector<fs::path> dirs = { fs::path("certs") / host, fs::path("certs") };
    if (fs::path r = legacy_user_root(); !r.empty()) {
        dirs.push_back(r / "consoles" / host);
        dirs.push_back(r / "dsr2161");     // where the lab enrolled these certs
        dirs.push_back(r);
    }
    for (const fs::path& d : dirs) {
        fs::path crt = d / (string(base) + ".crt"), key = d / (string(base) + ".key");
        if (fs::exists(crt, ec) && fs::exists(key, ec)) return { crt.string(), key.string() };
    }
    return {};
}

// Directory holding a host's enrolled video client cert (back-compat for callers
// that want the folder). Empty if none found.
inline fs::path legacy_dir(const string& host) {
    auto id = legacy_identity(host, "client");
    return id.first.empty() ? fs::path() : fs::path(id.first).parent_path();
}

// Self-service identity: on first use, mint a client (CN=Relay) and a system
// (DSView "System") certificate into the per-user config dir if none is found
// anywhere legacy_identity() looks. Nothing secret ships — the appliance accepts
// these because, in Trust-All mode, it authenticates on the certificate identity,
// not on a real CA secret. Idempotent; a no-op once the certs exist.
inline void legacy_ensure_identities(const string& host) {
    // Prefer the portable layout: a certs/ folder next to the binary, so an unzipped
    // bundle stays self-contained and movable. Fall back to the per-user config dir
    // only if that isn't writable (e.g. installed somewhere read-only).
    std::vector<fs::path> targets = { fs::path("certs") };
    if (fs::path r = legacy_user_root(); !r.empty()) targets.push_back(r);
    auto mint = [&](const char* base, ident::Identity (*make)()) {
        if (!legacy_identity(host, base).first.empty()) return;   // already have one; never overwrite
        for (const fs::path& dir : targets) {
            std::error_code ec; fs::create_directories(dir, ec);
            fs::path crt = dir / (string(base) + ".crt"), key = dir / (string(base) + ".key");
            try {
                ident::Identity id = make();
                ident::write_pem(id, crt.string(), key.string());
#ifndef _WIN32
                std::error_code pe; fs::permissions(key, fs::perms::owner_read | fs::perms::owner_write, pe);
#endif
                return;                               // generated successfully
            } catch (const std::exception&) { /* not writable here; try the next location */ }
        }
        throw std::runtime_error("Could not create a local '" + string(base) +
                                 "' identity (no writable certs/ folder or config dir)");
    };
    mint("client", ident::make_client);
    mint("system", ident::make_system);
}

// One AVSP socket (login channel over TLS, or plaintext video channel), exposing
// the same minimal surface the pump loop needs: framed receive, raw send,
// readiness, and a BEEF control helper.
class LegacyLink {
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> transport_{nullptr,curl_easy_cleanup};
    SSL_CTX* ctx_=nullptr; SSL* ssl_=nullptr; curl_socket_t fd_=CURL_SOCKET_BAD;
    std::atomic<bool>& stop_;
    bool ready(bool writing,int ms){
        if(stop_)throw std::runtime_error("Closed");
        fd_set set;FD_ZERO(&set);FD_SET(fd_,&set);
        timeval tv{ms/1000,(ms%1000)*1000};
        int n=select(int(fd_+1),writing?nullptr:&set,writing?&set:nullptr,nullptr,&tv);
        if(n<0)throw std::runtime_error("Socket error");
        return n>0;
    }
    void io(unsigned char* p,size_t size,bool writing,int seconds){
        auto limit=Clock::now()+std::chrono::seconds(seconds);
        while(size){
            if(stop_)throw std::runtime_error("Closed");
            if(Clock::now()>=limit)throw std::runtime_error("Console timed out");
            if(!ssl_){
                if(!ready(writing,150))continue;
                int n=writing? ::send(fd_,(const char*)p,int(size),0) : ::recv(fd_,(char*)p,int(size),0);
                if(n<=0)throw std::runtime_error("Console connection closed");
                p+=n;size-=n;
            }else{
                ERR_clear_error();
                int n=writing?SSL_write(ssl_,p,int(size)):SSL_read(ssl_,p,int(size));
                if(n>0){p+=n;size-=n;continue;}
                int e=SSL_get_error(ssl_,n);
                if(e!=SSL_ERROR_WANT_READ&&e!=SSL_ERROR_WANT_WRITE)throw std::runtime_error("Console TLS closed");
                if(!ready(e==SSL_ERROR_WANT_WRITE,150))continue;
            }
        }
    }
    static string spki_pin(X509* cert){
        unsigned char* der=nullptr;int n=cert?i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert),&der):0;
        if(n<=0)throw std::runtime_error("Missing console key");
        unsigned char digest[32],out[45];unsigned len=0;
        bool ok=EVP_Digest(der,n,digest,&len,EVP_sha256(),nullptr)==1;
        OPENSSL_free(der);
        if(!ok||len!=32||EVP_EncodeBlock(out,digest,32)!=44)throw std::runtime_error("Console key digest failed");
        return "sha256//"+string((char*)out);
    }
public:
    string key;
    LegacyLink(const LegacyLink&)=delete;
    LegacyLink& operator=(const LegacyLink&)=delete;
    ~LegacyLink(){ if(ssl_)SSL_free(ssl_); if(ctx_)SSL_CTX_free(ctx_); } // curl owns/closes the socket

    // Login channel: TLS to 2068 with the enrolled client certificate.
    LegacyLink(const string& host,const LegacyConfig& cfg,std::atomic<bool>& cancelled,bool tls):stop_(cancelled){
        relay_openssl_init();   // 1.0.2 needs explicit init before RC4-MD5 resolves
        if(!std::regex_match(host,std::regex("[A-Za-z0-9.-]+")))throw std::runtime_error("Invalid switch address");
        transport_.reset(curl_easy_init());
        CURL* c=transport_.get();
        if(!c)throw std::runtime_error("Console transport init failed");
        string url=string("http://")+host+":"+(tls?"2068":"8192")+"/";   // CONNECT_ONLY: scheme unused
        curl_easy_setopt(c,CURLOPT_URL,url.c_str());
        curl_easy_setopt(c,CURLOPT_CONNECT_ONLY,1L);
        curl_easy_setopt(c,CURLOPT_PROXY,"");
        curl_easy_setopt(c,CURLOPT_TIMEOUT,7L);
        curl_easy_setopt(c,CURLOPT_TCP_NODELAY,1L);
        if(curl_easy_perform(c)!=CURLE_OK||curl_easy_getinfo(c,CURLINFO_ACTIVESOCKET,&fd_)!=CURLE_OK||fd_==CURL_SOCKET_BAD)
            throw std::runtime_error("Cannot reach the DSR console service");
#ifndef _WIN32
        if(fd_>=FD_SETSIZE)throw std::runtime_error("Socket limit");
#endif
        if(!tls)return;                       // video channel is plaintext on the 2161
        ctx_=SSL_CTX_new(TLS_client_method());
        if(!ctx_||SSL_CTX_set_cipher_list(ctx_,RELAY_LEGACY_CIPHERS)!=1)
            throw std::runtime_error("This OpenSSL lacks RC4/DES; build the private legacy OpenSSL");
        SSL_CTX_set_options(ctx_,SSL_OP_NO_TLSv1_1|SSL_OP_NO_TLSv1_2); // 2005 firmware: TLS 1.0 at most
        SSL_CTX_set_verify(ctx_,SSL_VERIFY_NONE,nullptr);              // verified by pin below
        if(!cfg.cert.empty()&&(SSL_CTX_use_certificate_file(ctx_,cfg.cert.c_str(),SSL_FILETYPE_PEM)!=1||
             SSL_CTX_use_PrivateKey_file(ctx_,cfg.key.c_str(),SSL_FILETYPE_PEM)!=1||
             SSL_CTX_check_private_key(ctx_)!=1))
            throw std::runtime_error("Enrolled client certificate/key invalid");
        ssl_=SSL_new(ctx_);
        if(!ssl_||SSL_set_fd(ssl_,int(fd_))!=1)throw std::runtime_error("TLS setup failed");
        auto until=Clock::now()+10s;
        for(;;){
            ERR_clear_error();int n=SSL_connect(ssl_);if(n==1)break;
            int e=SSL_get_error(ssl_,n);
            if(e!=SSL_ERROR_WANT_READ&&e!=SSL_ERROR_WANT_WRITE)throw std::runtime_error("DSR legacy TLS negotiation failed");
            if(Clock::now()>=until)throw std::runtime_error("Console timed out");
            ready(e==SSL_ERROR_WANT_WRITE,150);
        }
        X509* cert=SSL_get_peer_certificate(ssl_);
        key=spki_pin(cert);
        if(cert)X509_free(cert);
    }
    bool pending(int ms){return (ssl_&&SSL_pending(ssl_)>0)||ready(false,ms);}
    Bytes read_bytes(size_t n,int t=8){Bytes b(n);io(b.data(),n,false,t);return b;}
    void send_bytes(const Bytes& b){Bytes c=b;io(c.data(),c.size(),true,6);}
    Bytes receive(unsigned& type,int timeout=8){
        auto h=read_bytes(8,timeout);type=be16(h.data()+4);unsigned n=be16(h.data()+6);
        if(n<8)throw std::runtime_error("Invalid console header");
        return read_bytes(n-8);
    }
    void control(unsigned op,unsigned a=0,unsigned b=0){
        Bytes d(16);std::copy_n("BEEF",4,d.data());
        d[4]=op>>8;d[5]=op;d[7]=16;d[8]=a>>8;d[9]=a;d[10]=b>>8;d[11]=b;
        send_bytes(d);
    }
};

class LegacyViewer {
    std::atomic<bool> leaving{false},ready{false};
    std::atomic<unsigned> enhDepth_{1};                 // live frame-stack depth (1 = off)
    std::atomic<int>      enhMode_{Accumulator::Add};   // live blend mode
    std::atomic<bool>     enhSharp_{false};             // live unsharp edge enhancement
public:
    Input input;
    bool live()const{return ready;}
    bool can_mount()const{return false;}   // the 2161 generation has no virtual media
    // Live video enhancement: change the frame-stack depth/mode/sharpen mid-session so
    // the operator can toggle and watch the same screen change. The pump loop picks this
    // up on its next iteration (reconfigures the Accumulator; applies sharpen per frame).
    void set_enhance(unsigned depth,Accumulator::Mode mode,bool sharp){ enhDepth_=depth?depth:1; enhMode_=mode; enhSharp_=sharp; }
private:
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::thread worker;
    std::shared_ptr<Picture> latest;
    string state="Opening console...";
    void report(string s){std::lock_guard<std::mutex> l(mutex);state=std::move(s);}

    void stream(const string& address,const LegacyConfig& cfg){
        // 1. login channel (2068/TLS, client cert), 216-byte AVSP login frame.
        LegacyLink control(address,cfg,stop,true);
        if(control.key!=cfg.pin)throw std::runtime_error("Console key changed");
        if(cfg.user.empty()||cfg.user.size()>96||cfg.password.size()>96||!cfg.port||cfg.port>255||cfg.cascade>255)
            throw std::runtime_error("Invalid console credentials");
        Bytes login(8);std::copy_n("BEEF",4,login.data());login[4]=1;login[5]=1; // [4..5] type 0x0101
        auto padfield=[&](const string& s){     // one length byte + value padded to 96
            login.push_back((unsigned char)s.size());
            login.insert(login.end(),s.begin(),s.end());
            login.insert(login.end(),96-s.size(),0);
        };
        padfield(cfg.user);padfield(cfg.password);
        login.insert(login.end(),8,0);          // RIP ID (zero for a direct port)
        login.push_back(cfg.port);login.push_back(cfg.cascade);
        unsigned char rnd[4];if(RAND_bytes(rnd,4)!=1)throw std::runtime_error("Random generator error");
        login.insert(login.end(),rnd,rnd+4);    // client random
        login[6]=login.size()>>8;login[7]=login.size();   // total length at [6..7]
        control.send_bytes(login);
        unsigned type=0;auto result=control.receive(type,35);
        if(type!=0x8300||result.size()<8||result[0])
            throw std::runtime_error("Switch declined the session. Check the port and credentials.");
        // appliance random at body[4..7] (reply[12..15]); binds the video channel.
        unsigned char assoc[8];std::copy_n(rnd,4,assoc);std::copy_n(result.data()+4,4,assoc+4);

        // 2. video channel (8192, plaintext), 16-byte bind frame.
        LegacyLink video(address,cfg,stop,false);
        Bytes bind(16);bind[4]=1;bind[5]=1;bind[7]=16;std::copy_n(assoc,8,bind.data()+8);
        video.send_bytes(bind);
        auto ack=video.receive(type);
        if(type!=0x84||ack.empty()||ack[0])throw std::runtime_error("Video connection declined");

        // 3. control kick. 1024=HEARTBEAT, 516=keyboard-LED status, 768=REQUESTSETUPDATA,
        //    770=SETDISPLAYAREA(1024x768). 1027=CMD_SESSIONCONTROL_COLORDEPTH: its frame
        //    (PacketAVSP.setCmdSetColorDepth) is byte[9]=depth, byte[10]=1, byte[11]=save.
        //    DEFAULT_COLOR_DEPTH=15 (DVC15, full color); the old value 3 asked for 3-bit —
        //    which the 2161 serves as flat grayscale. control(1027,15,0x0100) -> byte[9]=15,
        //    byte[10]=1, byte[11]=0: verified to flip the stream from mono to full color.
        control.control(1024);control.control(516);control.control(1027,15,0x0100);
        control.control(768);control.control(770,1024,768);

        // 4. shared pump loop into the same Picture buffer, with overlay. Depth/mode
        //    are live-adjustable (set_enhance): re-read each lap and reconfigure.
        Accumulator overlay(cfg.accumulate,cfg.blend);
        unsigned depth=cfg.accumulate?cfg.accumulate:1;
        Accumulator::Mode mode=cfg.blend;
        unsigned refresh_ms=cfg.refresh_ms?cfg.refresh_ms:(depth>1?250u:0u);
        auto tick=Clock::now(),confirm=tick,refresh=tick;
        unsigned packets=0,frames=0;
        Dvc decoder;
        report("Connected. Waiting for video...");
        // Drain the appliance's status off the (half-duplex) control socket so it keeps reading us.
        auto drain_status=[&]{while(control.pending(0)){unsigned t;control.receive(t);}};
        // Mouse pacing (matches DSView's m_nMouseThrottleTime / MAX_UNACKNOWLEDGED_MOUSE_PACKETS):
        // the appliance paces mouse input and wedges if flooded. We send at most one pure move per
        // throttle window, keeping only the latest position (lossless for absolute positioning), and
        // always forward button/wheel transitions immediately. This is the real fix for "mouse moves
        // briefly then dies" — Windows WM_MOUSEMOVE fires far faster than GTK motion, so only Windows
        // overran the appliance (and heavier DVC15 color left it even less input headroom).
        const auto throttle=std::chrono::milliseconds(15);
        auto mouseSent=Clock::now()-std::chrono::seconds(1);
        Bytes pendingMove; int lastButtons=0;
        auto is_mouse=[](const Bytes& e){return e.size()>=16&&e[4]==2&&e[5]==1;};
        while(!stop){
            bool closing=leaving.load();
            drain_status();
            { auto evs=input.drain();
              for(auto& event:evs){
                  auto now=Clock::now();
                  if(is_mouse(event)){
                      bool wheel=event[14]||event[15];
                      bool move=!wheel&&int(event[9])==lastButtons;   // same-button motion → paceable
                      if(move&&now-mouseSent<throttle){pendingMove=event;continue;}
                      lastButtons=event[9];mouseSent=now;pendingMove.clear();
                  }
                  control.send_bytes(event);
                  drain_status();
              }
            }
            if(!pendingMove.empty()&&Clock::now()-mouseSent>=throttle){     // deliver the final rest position
                control.send_bytes(pendingMove);pendingMove.clear();mouseSent=Clock::now();drain_status();
            }
            if(closing)break;
            unsigned wd=enhDepth_.load(); if(!wd)wd=1;
            Accumulator::Mode wm=Accumulator::Mode(enhMode_.load());
            if(wd!=depth||wm!=mode){
                depth=wd;mode=wm;overlay.configure(depth,mode);
                if(!cfg.refresh_ms)refresh_ms=(depth>1?250u:0u);  // stacking needs fresh captures
            }
            bool end=false;
            if(video.pending(input.capturing()?10:50)){
                auto body=video.receive(type);
                ++packets;
                if(auto image=decoder.accept(body,type&0xff)){
                    bool sharp=enhSharp_.load();
                    auto shown=overlay.blend(image);
                    if(sharp)shown=sharpen(shown);
                    unsigned vw=shown->width,vh=shown->height;
                    std::lock_guard<std::mutex> l(mutex);
                    latest=std::move(shown);end=true;ready=true;
                    string tag=depth>1?(string(mode==Accumulator::Average?"Averaged":"Stacked")+" video x"+std::to_string(depth))
                                      :string("Unencrypted video");
                    if(sharp)tag+=" +sharp";
                    state=tag+"  /  "+std::to_string(vw)+"x"+std::to_string(vh)
                          +"  /  Frame "+std::to_string(++frames);
                }
            }
            auto now=Clock::now();
            if(packets&&(end||packets>=48||now-confirm>1s)){
                Bytes count(16);count[7]=16;count[8]=packets;
                video.send_bytes(count);packets=0;confirm=now;
            }
            if(refresh_ms&&now-refresh>std::chrono::milliseconds(refresh_ms)){
                control.control(769);refresh=now; // FULLSCREENREFRESH: fresh capture for overlay
            }
            if(now-tick>5s){control.control(1024);tick=now;}
        }
    }
public:
    ~LegacyViewer(){close();}
    void close(){
        input.capture(false);leaving=true;
        if(!ready)stop=true;
        if(worker.joinable())worker.join();
    }
    void start(string address,LegacyConfig cfg){
        enhDepth_=cfg.accumulate?cfg.accumulate:1; enhMode_=cfg.blend; enhSharp_=false;
        worker=std::thread([this,address,cfg]{
            try{stream(address,cfg);}
            catch(const std::exception& e){report(string("Closed: ")+e.what());}
            ready=false;
        });
    }
    std::shared_ptr<Picture> take(string& message){
        std::lock_guard<std::mutex> l(mutex);message=state;
        if(ready)message=string(input.capturing()?"CONTROL (F12 to release)":"View only (F12 for keyboard and mouse)")+"  /  "+message;
        return std::move(latest);
    }
};
}
