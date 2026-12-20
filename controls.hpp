#pragma once
#include "dvc.hpp"
#include <algorithm>
#include <set>
#include <mutex>
#include <deque>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace dsr {
// Opt-in mouse/input tracing: set AVOBUCK_MOUSELOG=<file> to capture how screen
// coords map to source coords and how the queue behaves. No-op unless set.
inline std::FILE* mlog_file(){ static std::FILE* f=[]{ const char* p=std::getenv("AVOBUCK_MOUSELOG"); return p?std::fopen(p,"w"):(std::FILE*)nullptr; }(); return f; }
#define MLOG(...) do{ if(std::FILE* mf=::dsr::mlog_file()){ std::fprintf(mf,__VA_ARGS__); std::fflush(mf);} }while(0)
struct Viewport {
    int x=0,y=0,w=0,h=0,sw=0,sh=0;
    static Viewport fit(int width,int height,int sourceW,int sourceH,bool native=false){
        if(std::min({width,height,sourceW,sourceH})<=0)return {};
        double scale=std::min(double(width)/sourceW,double(height)/sourceH);
        if(native)scale=std::min(scale,1.);
        int w=std::max(1,int(std::round(sourceW*scale))),h=std::max(1,int(std::round(sourceH*scale)));
        return {(width-w)/2,(height-h)/2,w,h,sourceW,sourceH};
    }
    bool map(int& a,int& b,bool clamp=false)const{
        if(!w||!h||(!clamp&&(a<x||b<y||a>=x+w||b>=y+h)))return false;
        auto project=[](int v,int size,int src){return int(std::round(double(std::clamp(v,0,size-1))*(src-1)/std::max(1,size-1)));};
        a=project(a-x,w,sw);b=project(b-y,h,sh);return true;
    }
};
// Physical PC set-1 and Linux evdev share the first 83 scan codes.
inline unsigned usage(unsigned sc){
    static constexpr unsigned char map[]={
        0,41,30,31,32,33,34,35,36,37,38,39,45,46,42,43,
        20,26,8,21,23,28,24,12,18,19,47,48,40,224,4,22,
        7,9,10,11,13,14,15,51,52,53,225,49,29,27,6,25,
        5,17,16,54,55,56,229,85,226,44,57,58,59,60,61,62,
        63,64,65,66,67,83,71,95,96,97,86,92,93,94,87,89,
        90,91,98,99,0,0,100,68,69};
    if(sc<sizeof(map))return map[sc];
    switch(sc){
        case 96:return 88;case 97:return 228;case 98:return 84;case 99:return 70;
        case 100:return 230;case 102:return 74;case 103:return 82;case 104:return 75;
        case 105:return 80;case 106:return 79;case 107:return 77;case 108:return 81;
        case 109:return 78;case 110:return 73;case 111:return 76;case 119:return 72;
        case 125:return 227;case 126:return 231;case 127:return 101;
    }
    return 0;
}
inline unsigned win_key(unsigned scan,bool ext){
    if(!ext)return usage(scan);
    switch(scan){
        case 28:return 88;case 29:return 228;case 53:return 84;case 55:return 70;
        case 56:return 230;case 71:return 74;case 72:return 82;case 73:return 75;
        case 75:return 80;case 77:return 79;case 79:return 77;case 80:return 81;
        case 81:return 78;case 82:return 73;case 83:return 76;case 91:return 227;
        case 92:return 231;case 93:return 101;default:return usage(scan);
    }
}
struct KeyMacro { const char* label; std::vector<unsigned> keys; };
inline const KeyMacro keyMacros[]={
    {"Ctrl+Alt+Del",{224,226,76}},{"Ctrl+Shift+Esc",{224,225,41}},
    {"Alt+Tab",{226,43}},{"Ctrl+Esc",{224,41}},
    {"Ctrl+Alt+F1",{224,226,58}},{"Ctrl+Alt+F2",{224,226,59}},
    {"Ctrl+Alt+F3",{224,226,60}},{"Ctrl+Alt+F4",{224,226,61}},
    {"Ctrl+Alt+F5",{224,226,62}},{"Ctrl+Alt+F6",{224,226,63}},
    {"Ctrl+Alt+F7",{224,226,64}},
    {"F11",{68}},{"F12",{69}}
};
class Input {
    std::mutex lock;
    std::deque<Bytes> queue;
    std::set<unsigned> keys;
    int buttons=0,x=0,y=0;
    bool enabled=false;
    static Bytes keyboard(unsigned code,bool down){
        return {'B','E','E','F',2,0,0,16,1,(unsigned char)!down,0,(unsigned char)code,0,0,0,0};
    }
    Bytes mouse(int wheel=0)const{
        Bytes p={'B','E','E','F',2,1,0,16,0,(unsigned char)buttons,0,0,0,0,0,0};
        p[10]=x>>8;p[11]=x;p[12]=y>>8;p[13]=y;p[14]=uint16_t(wheel)>>8;p[15]=wheel;
        return p;
    }
    void release(){
        for(auto k:keys)queue.push_back(keyboard(k,false));
        keys.clear();
        if(buttons){buttons=0;queue.push_back(mouse());}
        enabled=false;
    }
public:
    void capture(bool on){
        std::lock_guard<std::mutex> l(lock);
        if(!on)release();else enabled=true;
    }
    bool capturing(){std::lock_guard<std::mutex> l(lock);return enabled;}
    void key(unsigned code,bool down){
        std::lock_guard<std::mutex> l(lock);
        if(!enabled||!code||code>231)return;
        if(queue.size()>256){release();return;}
        if(down?!keys.insert(code).second:!keys.erase(code))return;
        queue.push_back(keyboard(code,down));
    }
    void chord(size_t index=0){
        std::lock_guard<std::mutex> l(lock);
        if(!enabled||!keys.empty()||queue.size()>250)return;
        if(index>=std::size(keyMacros))return;
        const auto& codes=keyMacros[index].keys;
        for(auto k:codes)queue.push_back(keyboard(k,true));
        for(auto it=codes.rbegin();it!=codes.rend();++it)queue.push_back(keyboard(*it,false));
    }
    void pointer(Viewport area,int a,int b,int mask,int wheel=0){
        std::lock_guard<std::mutex> l(lock);
        int ra=a,rb=b; bool inb=area.map(a,b,buttons!=0);
        MLOG("pointer raw=(%d,%d) area=(x%d y%d %dx%d / src %dx%d) map=(%d,%d) inbounds=%d mask=%d wheel=%d enabled=%d q=%zu\n",
             ra,rb,area.x,area.y,area.w,area.h,area.sw,area.sh,a,b,(int)inb,mask,wheel,(int)enabled,queue.size());
        if(!enabled||!inb)return;
        if(queue.size()>256){MLOG("  >> QUEUE OVERFLOW (%zu) -> release(), capture dropped\n",queue.size());release();return;}
        x=a;y=b;
        if(!queue.empty()&&queue.back()[5]==1&&buttons==mask&&!wheel&&
           !queue.back()[14]&&!queue.back()[15]&&!buttons)queue.pop_back();
        buttons=mask;queue.push_back(mouse(wheel));
    }
    std::deque<Bytes> drain(){
        std::lock_guard<std::mutex> l(lock);
        std::deque<Bytes> out;out.swap(queue);return out;
    }
};
}
