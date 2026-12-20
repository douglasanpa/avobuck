#pragma once
#include "appliance.hpp"
#include <filesystem>
#include <fstream>
#include <cstdlib>

namespace dsr {
namespace fs=std::filesystem;
inline fs::path switch_path(){
#ifdef _WIN32
    auto p=_wgetenv(L"LOCALAPPDATA");
    if(p && *p)return fs::path(p)/"Avobuck"/"switches.tsv";
#else
    auto p=std::getenv("XDG_CONFIG_HOME");
    if(p && *p)return fs::path(p)/"avobuck"/"switches.tsv";
    p=std::getenv("HOME");
    if(p && *p)return fs::path(p)/".config"/"avobuck"/"switches.tsv";
#endif
    return {};
}
using Switches=std::map<string,string>;
inline Switches known(bool console=false){
    Switches hosts;
    auto file=switch_path();
    if(console && !file.empty())file.replace_filename("consoles.tsv");
    std::ifstream in(file);
    string line;
    while(hosts.size()<64 && std::getline(in,line)){
        std::smatch m;
        if(std::regex_match(line,m,std::regex("([A-Za-z0-9.-]{1,253})\\t(sha256//[a-zA-Z0-9+/]{43}=)")))
            hosts[m[1].str()]=m[2].str();
    }
    return hosts;
}
inline bool remember(const string& host,const string& pin,bool console=false){
    auto file=switch_path();
    if(file.empty())return false;
    if(console)file.replace_filename("consoles.tsv");
    std::error_code ec;
    fs::create_directories(file.parent_path(),ec);
    if(ec)return false;
    auto hosts=known(console);
    if(hosts.count(host))return hosts.at(host)==pin;
    if(hosts.size()>=64)return false;
    std::ofstream out(file,std::ios::app);
    out<<host<<'\t'<<pin<<'\n';
    out.close();
    return bool(out);
}
inline string identify(const string& host,string* model=nullptr){
    string label;
    auto key=inspect_key(host,&label);
    auto saved=known();
    if(saved.count(host)&&saved.at(host)!=key)
        throw std::runtime_error("Saved switch key changed. Verify the switch before replacing its saved entry.");
    if(model)*model=label;
    return key;
}
}
