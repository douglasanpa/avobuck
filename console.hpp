#pragma once
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#endif
#include "switches.hpp"
#include "dell_targets.hpp"
#include "controls.hpp"
#include "media.hpp"
#include "openssl_compat.hpp"
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <functional>

namespace dsr {
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
inline string launch_link(const string& html,const string& name,const string& id){
    Form page(html);
    string result;
    int count=0;
    for(auto row:page.nodes("//tr[td/a/span[starts-with(@id,'name')]]")){
        int column=0;string target,state,link;
        for(auto cell=row->children;cell;cell=cell->next){
            if(!xmlStrEqual(cell->name,BAD_CAST "td"))continue;
            ++column;
            for(auto child=cell->children;child;child=child->next){
                if(column==1&&xmlStrEqual(child->name,BAD_CAST "a")){
                    auto s=prop(child);s.erase(0,s.find_first_not_of(" \n\r\t"));
                    s.erase(s.find_last_not_of(" \n\r\t")+1);target=s;
                }
                if(column==3&&xmlStrEqual(child->name,BAD_CAST "span"))state=prop(child);
            }
        }
        if(target!=name)continue;
        ++count;
        if(state!="Idle")throw std::runtime_error("Target is not idle. Refresh servers.");
        for(auto a:page.nodes("//td/div/a[contains(@href,'file=jnlp')]")){
            if(a->parent->parent->parent!=row)continue;
            string href=prop(a,"href");
            if(std::regex_match(href,std::regex("/cgi-bin/kvm[.]cgi[?]&file=jnlp&userID="+id+"&index=[0-9]+")))
                result=href.substr(href.find("jnlp"));
        }
    }
    if(count!=1||result.empty())throw std::runtime_error("No unique KVM launch link. Refresh or sign in again.");
    return result;
}
struct Ticket {
    string user,token;
    unsigned port=0,channel=0;
    bool dell=false;
    std::array<unsigned char,6> eid{};
};
inline std::array<unsigned char,6> dell_eid(const string& module){
    if(!std::regex_match(module,std::regex("[0-9a-fA-F]{6}-[0-9a-fA-F]{6}")))
        throw std::runtime_error("Unsupported Dell module ID");
    const string hex=module.substr(0,6)+module.substr(7);
    std::array<unsigned char,6> bytes{};
    for(size_t i=0;i<bytes.size();++i)
        bytes[i]=static_cast<unsigned char>(std::stoul(hex.substr(i*2,2),nullptr,16));
    if(bytes==std::array<unsigned char,6>{})throw std::runtime_error("Missing Dell module ID");
    return bytes;
}
inline Ticket ticket(string xml,unsigned physical=0,const string& module={}){
    xml.erase(0,xml.find_first_not_of(" \t\r\n"));
    if(xml.find("<!DOCTYPE")!=string::npos)throw std::runtime_error("Unexpected descriptor");
    std::unique_ptr<xmlDoc,decltype(&xmlFreeDoc)> doc(xmlReadMemory(xml.data(),xml.size(),nullptr,nullptr,
        XML_PARSE_NONET|XML_PARSE_NOERROR|XML_PARSE_NOWARNING),xmlFreeDoc);
    if(!doc||!xmlDocGetRootElement(doc.get())||!xmlStrEqual(xmlDocGetRootElement(doc.get())->name,BAD_CAST "jnlp"))
        throw std::runtime_error("No console ticket. Sign in again.");
    std::map<string,string> args,path;
    for(auto app=xmlDocGetRootElement(doc.get())->children;app;app=app->next)
        if(xmlStrEqual(app->name,BAD_CAST "application-desc"))
            for(auto arg=app->children;arg;arg=arg->next)if(xmlStrEqual(arg->name,BAD_CAST "argument")){
                auto s=prop(arg);auto sep=s.find('=');
                if(sep!=string::npos)args[s.substr(0,sep)]=s.substr(sep+1);
            }
    std::istringstream params(args["path"]);string field;
    while(std::getline(params,field,',')){
        auto n=field.find(':');if(n!=string::npos)path[field.substr(0,n)]=field.substr(n+1);
    }
    auto number=[](const string& s){
        if(!std::regex_match(s,std::regex("[0-9]{1,3}"))||std::stoi(s)>255)throw std::runtime_error("Unsupported console path");
        return unsigned(std::stoi(s));
    };
    if(physical){
        if(module.empty() || path["r"]!=module)
            throw std::runtime_error("Dell interface module does not match the selected connection.");
        if(!path["p"].empty()&&number(path["p"])!=physical)
            throw std::runtime_error("Dell target port changed. Refresh and retry.");
    }
    Ticket t{args["user"],args["password"],physical?physical:number(path["p"]),number(path["c"]),physical!=0};
    if(t.dell)t.eid=dell_eid(module);
    if(!t.port||t.user.empty()||t.user.size()>96||t.token.empty()||t.token.size()>96)
        throw std::runtime_error("Invalid console ticket");
    return t;
}

class Channel {
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> transport{curl_easy_init(),curl_easy_cleanup};
    std::unique_ptr<SSL_CTX,decltype(&SSL_CTX_free)> ctx{nullptr,SSL_CTX_free};
    std::unique_ptr<SSL,decltype(&SSL_free)> tls{nullptr,SSL_free};
    curl_socket_t fd=CURL_SOCKET_BAD;
    std::atomic<bool>& stop;
    const char* stage="initial APCP exchange";
    bool ready(bool writing,int ms){
        if(stop)throw std::runtime_error("Closed");
        fd_set set;FD_ZERO(&set);FD_SET(fd,&set);
        timeval timeout{ms/1000,(ms%1000)*1000};
        int n=select(int(fd+1),writing?nullptr:&set,writing?&set:nullptr,nullptr,&timeout);
        if(n<0)throw std::runtime_error("Socket error");
        return n>0;
    }
    void wait(bool writing,Clock::time_point until){
        while(Clock::now()<until)if(ready(writing,150))return;
        if(tls && !writing && !SSL_is_init_finished(tls.get()) &&
           BIO_number_written(SSL_get_wbio(tls.get())) && !BIO_number_read(SSL_get_rbio(tls.get())))
            throw std::runtime_error("Console TLS timeout on port 2068: no reply to ClientHello");
        throw std::runtime_error(string("Console timeout: ")+stage+(writing?" (send)":" (receive)"));
    }
    void io(unsigned char* p,size_t size,bool writing,int seconds){
        auto limit=Clock::now()+std::chrono::seconds(seconds);
        while(size){
            if(stop)throw std::runtime_error("Closed");
            if(!tls){
                wait(writing,limit);
                int n=writing?send(fd,(const char*)p,int(size),0):recv(fd,(char*)p,int(size),0);
                if(n<=0)throw std::runtime_error(string("Console connection closed during ")+stage);
                p+=n;size-=n;
            }else{
                ERR_clear_error();
                int n=writing?SSL_write(tls.get(),p,int(size)):SSL_read(tls.get(),p,int(size));
                if(n>0){p+=n;size-=n;continue;}
                int e=SSL_get_error(tls.get(),n);
                if(e!=SSL_ERROR_WANT_READ && e!=SSL_ERROR_WANT_WRITE)throw std::runtime_error("Console TLS connection closed");
                wait(e==SSL_ERROR_WANT_WRITE,limit);
            }
        }
    }
public:
    string key;
    explicit Channel(const string& host,bool video,bool secure,std::atomic<bool>& cancelled,bool media=false,bool dell=false):stop(cancelled){
        relay_openssl_init();   // no-op on 1.1+; required on the static 1.0.2 Windows build
        auto c=transport.get();
        if(!c||!std::regex_match(host,std::regex("[A-Za-z0-9.-]+")))throw std::runtime_error("Invalid switch address");
        string url="http://"+host+":2068/";
        curl_easy_setopt(c,CURLOPT_URL,url.c_str());
        curl_easy_setopt(c,CURLOPT_CONNECT_ONLY,1L);
        curl_easy_setopt(c,CURLOPT_PROXY,"");
        curl_easy_setopt(c,CURLOPT_TIMEOUT,7L);
        curl_easy_setopt(c,CURLOPT_TCP_NODELAY,1L);
        if(curl_easy_perform(c)!=CURLE_OK||curl_easy_getinfo(c,CURLINFO_ACTIVESOCKET,&fd)!=CURLE_OK||fd==CURL_SOCKET_BAD)
            throw std::runtime_error("Cannot reach the DSR console service");
#ifndef _WIN32
        if(fd>=FD_SETSIZE)throw std::runtime_error("Socket limit");
#endif
        Bytes setup(53);std::copy_n("APCP",4,setup.data());setup[7]=53;setup[8]=1;setup[12]=media?2:video?4:3;
        setup[19]=media?1:8;setup[20]=32;
        if(RAND_bytes(setup.data()+21,32)!=1)throw std::runtime_error("Random generator error");
        send_bytes(setup);auto reply=read_bytes(53);
        if(!std::equal(reply.begin(),reply.begin()+4,"APCP")||be16(&reply[8])!=0x8100||be16(&reply[18]))
            throw std::runtime_error("Unsupported console negotiation");
        if(media){
            unsigned caps=dsr::media::word(reply,14);
            if(caps!=1&&caps!=4)throw std::runtime_error("Unsupported media connection");
            secure=caps==4;
        }
        if(!secure)return;
        stage="TLS handshake";
        ctx.reset(SSL_CTX_new(TLS_client_method()));
        if(!ctx||!SSL_CTX_set_min_proto_version(ctx.get(),TLS1_2_VERSION)||
           !SSL_CTX_set_max_proto_version(ctx.get(),TLS1_2_VERSION)||
           !SSL_CTX_set_cipher_list(ctx.get(),"AES128-SHA"))throw std::runtime_error("TLS setup failed");
        tls.reset(SSL_new(ctx.get()));
        if(!tls||SSL_set_fd(tls.get(),int(fd))!=1)throw std::runtime_error("TLS setup failed");
        // The 2162DS can acknowledge APCP before the TLS service is ready.
        // Wait only on Dell secure channels. Keep cancellation responsive.
        if(dell){
            stage="Dell APCP transition";
            for(int i=0;i<15 && !ready(false,100);++i){}
            stage="TLS handshake";
        }
        auto until=Clock::now()+10s;
        for(;;){
            ERR_clear_error();int n=SSL_connect(tls.get());if(n==1)break;
            int e=SSL_get_error(tls.get(),n);
            if(e!=SSL_ERROR_WANT_READ && e!=SSL_ERROR_WANT_WRITE){
                auto reason=ERR_reason_error_string(ERR_peek_last_error());
                throw std::runtime_error(string("Console TLS failed: ")+(reason?reason:"connection closed"));
            }
            wait(e==SSL_ERROR_WANT_WRITE,until);
        }
        stage="console data";
        X509* cert=SSL_get0_peer_certificate(tls.get());
        unsigned char digest[32],out[45];unsigned len=0;
        unsigned char* der=nullptr;
        int bytes=cert?i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert),&der):0;
        bool ok=bytes>0&&EVP_Digest(der,bytes,digest,&len,EVP_sha256(),nullptr);
        OPENSSL_free(der);
        if(!ok||len!=32||EVP_EncodeBlock(out,digest,32)!=44)
            throw std::runtime_error("Missing console key");
        key="sha256//"+string((char*)out);
    }
    bool pending(int ms){return (tls&&SSL_pending(tls.get())>0)||ready(false,ms);}
    Bytes read_bytes(size_t n,int t=8){Bytes b(n);io(b.data(),n,false,t);return b;}
    void send_bytes(Bytes b){io(b.data(),b.size(),true,6);}
    Bytes receive(unsigned& type,int timeout=8){
        auto h=read_bytes(8,timeout);type=be16(h.data()+4);auto n=be16(h.data()+6);
        if(n<8)throw std::runtime_error("Invalid console header");
        return read_bytes(n-8);
    }
    void control(unsigned op,unsigned a=0,unsigned b=0){
        Bytes data(16);std::copy_n("BEEF",4,data.data());
        data[4]=op>>8;data[5]=op;data[7]=16;data[8]=a>>8;data[9]=a;data[10]=b>>8;data[11]=b;
        send_bytes(data);
    }
};
// The Dell sends these short non-frame messages while no picture is available.
// Do not infer server power state from them or pass them to the DVC decoder.
inline bool dell_video_notice(unsigned type,const Bytes& body){
    return (type&255)==0x85 && body.size()==12 &&
           !(be16(body.data())==0xdead && be16(body.data()+2)==0xbeef);
}
// On the video socket only byte 5 selects the codec. Byte 4 varies by target.
inline std::shared_ptr<Picture> decode_video(Dvc& decoder,unsigned type,const Bytes& body){
    return decoder.accept(body,type&0xff);
}
// Diagnose only public framing and the defined status field. Never log payloads.
inline void check_console_reply(unsigned type,const Bytes& result){
    if(type!=0x8300){
        std::ostringstream message;
        message<<"Unexpected console reply 0x"<<std::hex<<type<<std::dec
               <<" ("<<result.size()<<" body bytes)";
        throw std::runtime_error(message.str());
    }
    if(result.size()<8)
        throw std::runtime_error("Short console reply ("+std::to_string(result.size())+" body bytes)");
    if(result[0])
        throw std::runtime_error("Switch declined session (status "+std::to_string(unsigned(result[0]))+
                                 ", "+std::to_string(result.size())+" body bytes)");
}
class Viewer {
    std::atomic<bool> leaving{false},ready{false},vm{false};
    std::atomic<unsigned> enhDepth_{1};                 // live frame-stack depth (1 = off)
    std::atomic<int>      enhMode_{Accumulator::Add};   // live blend mode
    std::atomic<bool>     enhSharp_{false};             // live unsharp edge enhancement
    std::array<unsigned char,8> association{};
    string server,consoleKey;
public:
    Input input;
    Media<Channel> media;
    bool live()const{return ready;}
    // Live video enhancement (the 8030 ADC is conservative too): stack/average/sharpen
    // captures mid-session. The pump loop picks this up on its next lap.
    void set_enhance(unsigned depth,Accumulator::Mode mode,bool sharp){ enhDepth_=depth?depth:1; enhMode_=mode; enhSharp_=sharp; }
    bool can_mount()const{return ready&&vm;}
    void mount(const std::filesystem::path& path){
        if(can_mount())media.mount(path,server,consoleKey,association);
    }
private:
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::thread worker;
    std::shared_ptr<Picture> latest;
    string state="Opening console...";
    void report(string s){std::lock_guard<std::mutex> l(mutex);state=std::move(s);}
    void stream(const string& address,const string& expected,const Ticket& t){
        Channel control(address,false,true,stop,false,t.dell);
        if(control.key!=expected)throw std::runtime_error("Console key changed");
        Bytes hello(216);std::copy_n("BEEF",4,hello.data());hello[4]=1;hello[7]=216;
        hello[8]=t.user.size();std::copy(t.user.begin(),t.user.end(),hello.begin()+9);
        hello[105]=t.token.size();std::copy(t.token.begin(),t.token.end(),hello.begin()+106);
        // Experimental Dell layout: six EID octets then two reserved bytes.
        if(t.dell)std::copy(t.eid.begin(),t.eid.end(),hello.begin()+202);
        hello[210]=t.port;hello[211]=t.channel;
        if(RAND_bytes(&hello[212],4)!=1)throw std::runtime_error("Random generator error");
        control.send_bytes(hello);unsigned type=0;
        auto result=control.receive(type,35);
        check_console_reply(type,result);
        if(result[3]&1)throw std::runtime_error("Unsupported single-channel mode");
        bool secure=result[3]&2;
        Channel video(address,true,secure,stop,false,t.dell);
        if(secure&&video.key!=expected)throw std::runtime_error("Video key mismatch");
        Bytes init(16);init[4]=1;init[5]=1;init[7]=16;
        std::copy_n(hello.data()+212,4,init.data()+8);std::copy_n(result.data()+4,4,init.data()+12);
        std::copy_n(init.begin()+8,8,association.begin());
        video.send_bytes(init);
        auto ack=video.receive(type);
        if(type!=132||ack.size()!=8||ack[0])throw std::runtime_error("Video connection declined");
        control.control(1024);control.control(516);
        // Dell DVC15, current session only (do not save the color preference).
        if(t.dell)control.control(1027,15,0x0100);
        else control.control(1027,3);
        control.control(768);control.control(770,1024,768);
        if(t.dell)control.control(769);
        // Frame stacking for the conservative capture ADC; depth/mode live-adjustable.
        Accumulator overlay(1,Accumulator::Add);
        unsigned depth=1;Accumulator::Mode mode=Accumulator::Add;
        auto tick=Clock::now(),confirm=tick,refresh=tick;
        unsigned refresh_ms=0;
        unsigned packets=0,frames=0,notifications=0;
        Dvc decoder;
        report("Connected. Waiting for video...");
        while(!stop){
            bool closing=leaving.load();
            for(auto& event:input.drain())control.send_bytes(event);
            if(closing)break;
            unsigned wd=enhDepth_.load(); if(!wd)wd=1;
            Accumulator::Mode wm=Accumulator::Mode(enhMode_.load());
            if(wd!=depth||wm!=mode){
                depth=wd;mode=wm;overlay.configure(depth,mode);
                refresh_ms=(depth>1?250u:0u);               // stacking needs fresh captures
            }
            if(control.pending(0)){
                auto packet=control.receive(type);
                if(type==0x8414&&!packet.empty())vm=packet[0]&1;
            }
            bool end=false;
            if(video.pending(input.capturing()?10:50)){
                auto body=video.receive(type);
                ++packets;
                if(t.dell && dell_video_notice(type,body)){
                    if(!frames)report("Connected. Waiting for video. Server power unknown.");
                    if(!notifications++)control.control(769);
                }else if(auto image=decode_video(decoder,type,body)){
                    bool sharp=enhSharp_.load();
                    auto shown=overlay.blend(image);
                    if(sharp)shown=sharpen(shown);
                    unsigned vw=shown->width,vh=shown->height;
                    std::lock_guard<std::mutex> l(mutex);
                    latest=std::move(shown);end=true;ready=true;
                    string base=secure?"TLS video":"Unencrypted video";
                    string tag=depth>1?(base+(mode==Accumulator::Average?" (avg x":" (stack x")+std::to_string(depth)+")"):base;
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
                control.control(769);refresh=now;           // FULLSCREENREFRESH: independent captures
            }
            if(now-tick>5s){control.control(1024);tick=now;}
        }
    }
public:
    ~Viewer(){close();}
    void close(){
        media.close();
        input.capture(false);leaving=true;
        if(!ready)stop=true;
        if(worker.joinable())worker.join();
    }
    void start(string address,string expected,Ticket t){
        server=address;consoleKey=expected;
        enhDepth_=1;enhMode_=Accumulator::Add;enhSharp_=false;
        worker=std::thread([this,address,expected,t]{
            try{stream(address,expected,t);}
            catch(const std::exception& e){report(string("Closed: ")+e.what());}
            ready=false;media.detach();
        });
    }
    std::shared_ptr<Picture> take(string& message){
        std::lock_guard<std::mutex> l(mutex);message=state;
        if(ready)message=string(input.capturing()?"CONTROL (F12 to release)":"View only (F12 for keyboard and mouse)")+"  /  "+message;
        auto m=media.status();if(!m.empty())message+="  /  "+m;
        return std::move(latest);
    }
};
inline string probe_console(const string& address,bool dell=false){
    std::atomic<bool> cancel{false};
    return Channel(address,false,true,cancel,false,dell).key;
}
inline Ticket open_target(Session& client,const string& name){
    if(client.dell){
        auto target=dell_select(client.dell_page("/target-table.php?showports=no&filter=&id=1&colcnt=4"),name);
        auto conn=dell_connection(client.dell_page("/connections-table.php?id=1&colcnt=2"),name);
        auto descriptor=client.dell_page("/session_launch.php?action=connect&sessionType=kvmLaunch&targetId="+target.number+"&browserType=64bit");
        return ticket(std::move(descriptor),conn.first,conn.second);
    }
    auto html=client.read(views.at("targets").page);
    return ticket(client.request(launch_link(html,name,client.id)));
}
}
