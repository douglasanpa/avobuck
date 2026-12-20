#pragma once
#include <cstdint>
#include <vector>
#include <stdexcept>
#include <memory>
#include <string>
#include <deque>
#include <algorithm>

namespace dsr {
using Bytes=std::vector<unsigned char>;
inline unsigned be16(const unsigned char* b){return b[0]*256u+b[1];}
struct Picture {
    unsigned width=0,height=0;
    std::vector<uint32_t> pixels;
};

// Temporal frame overlay. The DSR2161's capture ADC is weak, so a single
// frame reads thin and ghosty. Summing several independent captures of the
// same screen strengthens the true signal while uncorrelated noise grows
// only in quadrature. Depth 1 is a passthrough (no cost). Add mode (the
// default) is what strengthens a thin signal; Average mode denoises without
// changing brightness. Independent captures come from asking the switch for
// repeated full-screen refreshes (see LegacyViewer); for moving content the
// natural frame stream feeds it directly.
class Accumulator {
public:
    enum Mode { Add, Average };
private:
    unsigned depth_;
    Mode mode_;
    std::deque<std::vector<uint32_t>> frames_;
    Picture out_;
public:
    explicit Accumulator(unsigned depth=1,Mode mode=Add):depth_(depth?depth:1),mode_(mode){}
    void configure(unsigned depth,Mode mode){
        depth_=depth?depth:1;mode_=mode;
        while(frames_.size()>depth_)frames_.pop_front();
    }
    unsigned depth()const{return depth_;}
    // Combine the incoming frame with up to depth_-1 previous ones.
    std::shared_ptr<Picture> blend(const std::shared_ptr<Picture>& frame){
        if(!frame||depth_<=1)return frame;
        if(out_.width!=frame->width||out_.height!=frame->height){
            frames_.clear();out_.width=frame->width;out_.height=frame->height;
        }
        frames_.push_back(frame->pixels);
        while(frames_.size()>depth_)frames_.pop_front();
        out_.pixels.assign(frame->pixels.size(),0xff000000u);
        for(const auto& f:frames_)
            for(size_t i=0;i<f.size()&&i<out_.pixels.size();++i){
                uint32_t a=out_.pixels[i],p=f[i];
                unsigned r=((a>>16)&255)+((p>>16)&255);
                unsigned g=((a>>8)&255)+((p>>8)&255);
                unsigned b=(a&255)+(p&255);
                out_.pixels[i]=0xff000000u|(std::min(255u,r)<<16)|(std::min(255u,g)<<8)|std::min(255u,b);
            }
        if(mode_==Average && !frames_.empty()){
            unsigned n=unsigned(frames_.size());
            for(auto& px:out_.pixels){
                unsigned r=((px>>16)&255)/n,g=((px>>8)&255)/n,b=(px&255)/n;
                px=0xff000000u|(r<<16)|(g<<8)|b;
            }
        }
        return std::make_shared<Picture>(out_);
    }
    void reset(){frames_.clear();out_=Picture{};}
};

// Unsharp 3x3 edge enhancement for soft analog captures. Stacking lifts brightness/SNR
// but can't crispen a fuzzy stroke; this does. Kernel [0 -1 0; -1 5 -1; 0 -1 0] per
// channel, border pixels passed through. Returns a new Picture (input unchanged).
inline std::shared_ptr<Picture> sharpen(const std::shared_ptr<Picture>& in){
    if(!in||in->width<3||in->height<3)return in;
    unsigned w=in->width,h=in->height;
    auto out=std::make_shared<Picture>(*in);
    const auto& s=in->pixels; auto& d=out->pixels;
    for(unsigned y=1;y+1<h;++y)for(unsigned x=1;x+1<w;++x){
        size_t i=size_t(y)*w+x;
        auto ch=[&](int sh){
            int c=(s[i]>>sh)&255;
            int v=5*c-((s[i-1]>>sh)&255)-((s[i+1]>>sh)&255)-((s[i-w]>>sh)&255)-((s[i+w]>>sh)&255);
            return unsigned(v<0?0:v>255?255:v);
        };
        d[i]=0xff000000u|(ch(16)<<16)|(ch(8)<<8)|ch(0);
    }
    return out;
}
class Dvc {
    Bytes commands;
    Picture screen;
    bool active=false;
    unsigned format=0;
    static uint32_t indexed(unsigned index){
        // DSView palette order, a 5x5x5 color cube followed by three grays.
        static constexpr unsigned char order[128]={
            0,25,50,75,5,30,55,80,10,35,60,85,15,40,65,90,
            1,26,51,76,6,31,56,81,11,36,61,86,16,41,66,91,
            2,27,52,77,7,32,57,82,12,37,62,87,17,42,67,92,
            3,28,53,78,8,33,58,83,13,38,63,88,18,43,68,93,
            100,101,102,103,105,106,107,108,110,111,112,113,115,116,117,118,
            20,45,70,95,21,46,71,96,22,47,72,97,23,48,73,98,
            4,29,54,79,9,34,59,84,14,39,64,89,19,44,69,94,
            120,121,122,123,104,109,114,119,24,49,74,99,124,125,126,127,
        };
        static constexpr unsigned level[]={0,70,127,191,255};
        unsigned n=order[index];
        if(n>=125)return 0xff000000u | ((95+64*(n-125))*0x010101u);
        return 0xff000000u | (level[n%5]<<16) | (level[n/5%5]<<8) | level[n/25];
    }
public:
    std::shared_ptr<Picture> accept(const Bytes& body,unsigned codec=0x81){
        if(codec!=0x81&&codec!=0x82&&codec!=0x83&&codec!=0x8a)
            throw std::runtime_error("Unsupported video format (code "+std::to_string(codec)+")");
        if(body.size()<12 || be16(body.data())!=0xdead || be16(body.data()+2)!=0xbeef)
            throw std::runtime_error("Unexpected video packet");
        if(body[8]&1){
            unsigned w=be16(body.data()+6),h=be16(body.data()+4);
            if(!w||!h||w>4096||h>2160)throw std::runtime_error("Unsupported source dimensions");
            if(w!=screen.width||h!=screen.height){
                screen.width=w;screen.height=h;screen.pixels.assign(w*h,0);
            }
            commands.clear();active=true;format=codec;
        }
        if(!active)return {};
        if(format!=codec){
            active=false;
            throw std::runtime_error("Video format changed mid-frame");
        }
        if(commands.size()+body.size()>24*1024*1024)throw std::runtime_error("Oversized frame");
        commands.insert(commands.end(),body.begin()+12,body.end());
        if(!(body[8]&2))return {};
        active=false;
        auto pixels=screen.pixels;
        size_t x=0;
        for(size_t i=0;i<commands.size();){
            unsigned c=commands[i++],kind=c>>5;
            if(c&128){
                if(x>=pixels.size())throw std::runtime_error("Invalid pixel");
                if(codec==0x82){pixels[x++]=indexed(c&127);continue;}
                if(codec==0x83){pixels[x++]=0xff000000u|((c&127)*0x020202u);continue;}
                if(i==commands.size())throw std::runtime_error("Truncated pixel");
                unsigned p=((c&127)<<8)|commands[i++];
                if(codec==0x8a){
                    if(i==commands.size())throw std::runtime_error("Truncated RGB pixel");
                    p=(p<<8)|commands[i++];
                    pixels[x++]=0xff000000u|(p<<1);
                    continue;
                }
                pixels[x++]=0xff000000u|((p&31744)<<9)|((p&992)<<6)|((p&31)<<3);
                continue;
            }
            if(kind==3)throw std::runtime_error("Unsupported DVC encoding");
            unsigned count=c&31;
            for(int shift=5;shift<25 && i<commands.size() && (commands[i]>>5)==kind;shift+=5)
                count|=unsigned(commands[i++]&31)<<shift;
            if(count>pixels.size()-x)throw std::runtime_error("Video run outside frame");
            if(!kind){x+=count;continue;}
            size_t offset=kind==2?screen.width:1;
            if(x<offset && count)throw std::runtime_error("Invalid video reference");
            while(count--){pixels[x]=pixels[x-offset];++x;}
        }
        if(x!=pixels.size())throw std::runtime_error("Incomplete video frame");
        screen.pixels.swap(pixels);
        return std::make_shared<Picture>(screen);
    }
};
}
