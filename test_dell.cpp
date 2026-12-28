#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "console_select.hpp"
#include <cassert>
#include <iostream>
int main(){
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 1;
    dsr::Session s("switch.example","sha256//AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
    s.dell=true;
    dsr::check_console_reply(0x8300,dsr::Bytes(8));
    auto rejects=[](unsigned type,dsr::Bytes data,const std::string& expected){
        try{dsr::check_console_reply(type,data);}
        catch(const std::runtime_error& e){return std::string(e.what()).find(expected)!=std::string::npos;}
        return false;
    };
    assert(rejects(0x8100,{},"0x8100"));
    assert(rejects(0x8300,{},"Short"));
    assert(rejects(0x8300,dsr::Bytes(8,2),"status 2"));
    const std::string desc="<jnlp><application-desc><argument>user=test</argument>"
        "<argument>password=demo</argument>"
        "<argument>path=p:1,r:example,c:0</argument></application-desc></jnlp>";
    assert(dsr::ticket(desc,1,"example").dell);
    assert(!dsr::ticket(desc).dell);
    assert(s.local_path("https://switch.example/login.php")=="/login.php");
    assert(s.local_path("targets.php")=="/targets.php");
    for(auto p:{"https://foreign.example/","http://switch.example/","//outside","../invalid","/x\r\nInjected","https://switch.example.evil/"}){
        bool rejected=false;
        try{s.local_path(p);}catch(const std::runtime_error&){rejected=true;}
        assert(rejected);
    }
    s.dell_home=R"html(<html><table><tr id="table1r9"><td></td>
       <td id="table1r9c0"><a href="/target-overview.php?targetid=9">Server &amp; A</a>&nbsp;</td>
       <td id="table1r9c1"> USB&nbsp;</td><td id="table1r9c2">Idle&nbsp;</td>
       <td id="table1r9c3"><a href="javascript:sessionlaunch( 'kvmLaunch', '9' )">KVM Session</a></td>
       </tr></table></html>)html";
    auto target=dsr::dell_select(s.dell_home,"Server & A");
    assert(target.number=="9");
    auto busy=s.dell_home;
    busy.replace(busy.find("Idle"),4,"No Power");
    for(auto html:{busy,s.dell_home+s.dell_home}){
        try{dsr::dell_select(html,"Server & A");return 3;}
        catch(const std::runtime_error&){}
    }
    auto conn=dsr::dell_connection("<table><tr id='table1rr7'><td id='table1rr7c0'>KVM(7)-&gt;TEST-0001-&gt;Server &amp; A&nbsp;</td><td>KVM</td></tr></table>","Server & A");
    assert(conn.first==7&&conn.second=="TEST-0001");
    assert(dsr::dell_rows(s)=="Server & A\tUSB\tIdle\n");
    s.dell_home="<title>2162DS Explorer</title><form action='/login.php'></form></html>";
    try{dsr::dell_rows(s);return 2;}catch(const std::runtime_error& e){assert(std::string(e.what()).find("expired")!=std::string::npos);}
    std::cout<<"Dell offline tests passed\n";
}
