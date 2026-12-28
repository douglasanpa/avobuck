#pragma once
#include "appliance.hpp"
#include <cctype>
namespace dsr {
struct DellTarget {string number,name,type,state;};
inline string clean_label(string s){
    for(auto p=s.find("\xc2\xa0");p!=string::npos;p=s.find("\xc2\xa0"))
        s.replace(p,2," ");
    for(char& c:s)if((unsigned char)c<32)c=' ';
    s.erase(0,s.find_first_not_of(" "));
    s.erase(s.find_last_not_of(" ")+1);
    return s;
}
inline std::vector<DellTarget> dell_targets(const string& html){
    Form doc(html);
    std::vector<DellTarget> out;
    static const std::regex link(R"re(^\s*javascript:sessionlaunch\(\s*['"]kvmLaunch['"]\s*,\s*['"]([0-9]{1,9})['"]\s*\)\s*;?\s*$)re",std::regex::icase);
    for(auto a:doc.nodes("//a[contains(@href,'kvmLaunch')]")){
        string href=prop(a,"href");
        std::smatch match;
        if(!std::regex_match(href,match,link))continue;
        auto tr=a->parent;
        while(tr&&!xmlStrEqual(tr->name,BAD_CAST "tr"))tr=tr->parent;
        if(!tr)continue;
        string n=match[1].str(),prefix="table1r"+n;
        if(prop(tr,"id")!=prefix)continue;
        DellTarget t{n,{},{},{}};
        for(auto c=tr->children;c;c=c->next)if(xmlStrEqual(c->name,BAD_CAST "td")){
            string id=prop(c,"id");
            if(id==prefix+"c0")t.name=clean_label(prop(c));
            if(id==prefix+"c1")t.type=clean_label(prop(c));
            if(id==prefix+"c2")t.state=clean_label(prop(c));
        }
        if(!t.name.empty()&&!t.state.empty())out.push_back(t);
    }
    return out;
}
inline DellTarget dell_select(const string& html,const string& name){
    DellTarget selected;
    unsigned count=0;
    for(auto& target:dell_targets(html))if(target.name==name){selected=target;++count;}
    if(count!=1||selected.state!="Idle")
        throw std::runtime_error("Select a unique idle server. Refresh the Dell target list.");
    return selected;
}
inline std::pair<unsigned,string> dell_connection(const string& html,const string& name){
    Form doc(html);
    unsigned count=0,port=0;string module;
    static const std::regex pattern(R"re(^[^()]*\(([0-9]{1,2})\)->([A-Za-z0-9-]{1,48})->(.+)$)re");
    for(auto cell:doc.nodes("//td[starts-with(@id,'table1r')]")){
        string text=clean_label(prop(cell));
        std::smatch match;
        if(text.size()<400&&std::regex_match(text,match,pattern)&&match[3].str()==name){
            ++count;port=std::stoul(match[1].str());module=match[2].str();
        }
    }
    if(count!=1||!port||port>16)throw std::runtime_error("No unique direct Dell port for this server.");
    return {port,module};
}
inline string dell_rows(Session& s){
    string html=s.dell_home.empty()?s.dell_page("/home.php"):std::move(s.dell_home);
    s.dell_home.clear();
    if(dell_login_page(html))throw std::runtime_error("Dell session expired. Sign in again.");
    Form doc(html);
    if(!doc.nodes("//a[@href='/logout.php' or @href='logout.php']").empty())s.dell_logout="/logout.php";
    auto targets=dell_targets(html);
    if(targets.empty() && s.dellHomeConfirmed)
        targets=dell_targets(s.dell_page("/target-table.php?showports=no&filter=&id=1&colcnt=4"));
    string rows;
    for(auto& t:targets)rows+=t.name+"\t"+t.type+"\t"+t.state+"\n";
    if(rows.empty())throw std::runtime_error("No Dell target rows recognized.");
    return rows;
}
}
