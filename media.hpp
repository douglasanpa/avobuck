#pragma once
#include "dvc.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <thread>
#include <mutex>
#include <chrono>
#include <algorithm>
#include <string>

namespace dsr {
namespace media {
inline uint32_t word(const Bytes& b,size_t i){
    if(i+4>b.size())throw std::runtime_error("Truncated media request");
    return uint32_t(be16(&b[i]))*65536u+be16(&b[i+2]);
}
inline void put(Bytes& b,size_t i,uint32_t v){
    for(int j=3;j>=0;--j){b.at(i+j)=v;v>>=8;}
}
inline Bytes packet(unsigned op,unsigned drive,size_t size=12){
    Bytes b(size);std::copy_n("AVMP",4,b.begin());
    put(b,4,size);put(b,8,(op<<16)|drive);return b;
}
class Disc {
    std::ifstream file;
    uint32_t blocks;
public:
    explicit Disc(const std::filesystem::path& path){
        if(!std::filesystem::is_regular_file(path))throw std::runtime_error("Select a regular ISO file");
        file.open(path,std::ios::binary|std::ios::ate);
        std::streamoff n=file.tellg();
        if(n<17*2048||n%2048||n/2048>0xffffffffLL)throw std::runtime_error("Invalid ISO sector size");
        blocks=n/2048;
        file.seekg(16*2048+1);
        char magic[5]{};
        if(!file.read(magic,5)||std::string(magic,5)!="CD001")throw std::runtime_error("Expected an ISO 9660 image");
    }
    Bytes mapping(unsigned drive)const{
        Bytes b=packet(0x210,drive,44);put(b,12,2048);put(b,16,blocks);
        b[20]=1;b[21]=std::min(255u,blocks);b[23]=20;
        // Single data track and lead-out, with a two-second pregap.
        b[25]=18;b[26]=b[27]=1;b[29]=b[37]=0x14;b[30]=1;b[34]=2;b[38]=0xaa;
        uint64_t end=uint64_t(blocks)+150;
        b[41]=std::min<uint64_t>(255,end/4500);b[42]=end/75%60;b[43]=end%75;
        return b;
    }
    Bytes read(unsigned drive,uint32_t start,uint32_t count){
        if(!count||count>512||start>=blocks||count>blocks-start)throw std::runtime_error("ISO read outside image");
        Bytes b=packet(0x300,drive,20+2048*count);
        put(b,12,start);put(b,16,count);
        file.seekg(std::streamoff(start)*2048);
        if(!file.read(reinterpret_cast<char*>(&b[20]),count*2048))throw std::runtime_error("ISO read failed");
        return b;
    }
};
inline unsigned idle_cd(const Bytes& b){
    if(b.size()<14)throw std::runtime_error("Missing drive inventory");
    unsigned n=be16(&b[12]);
    if(b.size()<14+4*n)throw std::runtime_error("Short drive inventory");
    for(unsigned i=0;i<n;++i)if(b[14+i*4]==2&&b[15+i*4]==0)return i;
    throw std::runtime_error("No idle virtual CD drive");
}
template<class Link> Bytes receive(Link& link){
    Bytes h=link.read_bytes(10);
    auto n=word(h,4);
    if(!std::equal(h.begin(),h.begin()+4,"AVMP")||n<12||n>1048600)
        throw std::runtime_error("Invalid media response");
    auto body=link.read_bytes(n-10);
    h.insert(h.end(),body.begin(),body.end());return h;
}
template<class Link,class Report>
void serve(Link& link,Disc& disc,const std::array<unsigned char,8>& association,std::atomic<bool>& eject,Report report){
    using namespace std::chrono;
    auto login=packet(0x102,0,22);
    std::copy(association.begin(),association.end(),login.begin()+12);
    link.send_bytes(login);
    auto reply=receive(link);
    if(be16(&reply[8])!=0x8100||reply.size()<13||reply[12])throw std::runtime_error("Media login refused");
    link.send_bytes(packet(0x200,65535));
    int drive=-1;bool mounted=false;
    auto heartbeat=steady_clock::now(),started=heartbeat;
    while(!eject){
        auto now=steady_clock::now();
        if(!mounted&&now-started>seconds(20))throw std::runtime_error("No mount acknowledgement");
        if(now-heartbeat>seconds(5)){link.send_bytes(packet(0x400,0));heartbeat=now;}
        if(!link.pending(100))continue;
        auto b=receive(link);
        unsigned type=be16(&b[8]),id=be16(&b[10]);
        if(type==0x8110)throw std::runtime_error("Media session ended");
        if(type==0x8200){
            if(drive<0){
                drive=idle_cd(b);
                if(!eject)link.send_bytes(disc.mapping(drive));
            }
            continue;
        }
        if(drive<0||int(id)!=drive)continue;
        if(type==0x8410){
            if(word(b,12))throw std::runtime_error("Switch rejected media request");
            if(!mounted){mounted=true;report("ISO mounted (read-only)");}
        }else if(type==0x8240){report("ISO released by switch");return;}
        else if(type==0x8300){
            auto start=word(b,12),remaining=word(b,16),factor=word(b,20);
            if(!factor||!remaining||remaining>65536)throw std::runtime_error("Unsupported ISO transfer");
            while(remaining&&!eject){
                auto n=std::min({factor,remaining,512u});
                link.send_bytes(disc.read(drive,start,n));remaining-=n;start+=n;
            }
            if(!remaining)link.send_bytes(packet(0x410,drive,16));
        }else if(type==0x8310||type==0x8320){
            auto error=packet(0x410,drive,16);put(error,12,type==0x8310?3:1);link.send_bytes(error);
        }
    }
    if(drive>=0)link.send_bytes(packet(0x220,drive));
    report("Media session closed");
}
}
template<class Link> class Media {
    std::thread worker;
    std::atomic<bool> eject{false},cancel{false};
    std::mutex lock;
    std::string state;
    void report(std::string s){std::lock_guard<std::mutex> g(lock);state=std::move(s);}
public:
    std::atomic<bool> active{false};
    ~Media(){close();}
    void close(){eject=true;if(worker.joinable())worker.join();}
    void detach(){eject=true;}
    std::string status(){std::lock_guard<std::mutex> g(lock);return state;}
    void mount(std::filesystem::path path,std::string addr,std::string pin,std::array<unsigned char,8> association){
        if(active)return;
        close();active=true;eject=false;
        report("Opening ISO...");
        worker=std::thread([this,path,addr,pin,association]{
            try{
                media::Disc disc(path);
                Link link(addr,false,false,cancel,true);
                if(!link.key.empty()&&link.key!=pin)throw std::runtime_error("Media key changed");
                media::serve(link,disc,association,eject,[this](std::string s){report(s);});
            }catch(const std::exception& e){report(std::string("ISO: ")+e.what());}
            active=false;
        });
    }
};
}
