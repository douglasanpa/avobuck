#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "console_select.hpp"
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include <functional>
#include <thread>

using namespace dsr;
namespace {
using std::wstring;
using Task=std::function<void()>;
constexpr UINT done=WM_APP+1;
HWND window;
HINSTANCE instance;
bool busy=false,online=false;
string host,pin,user,model;
Family family=Family::Web;              // chosen by detect(); drives the client
string legacyUser="Admin",legacyPass;   // DSR2161 appliance credentials (no web session)
unsigned accumulate=1;                  // frame-overlay depth for weak-ADC legacy video
inline unsigned legacy_port(const string& target){
    auto n=target.find_last_not_of("0123456789");
    unsigned p=(n!=string::npos&&n+1<target.size())?std::stoul(target.substr(n+1)):0;
    return p?p:1;
}
std::unique_ptr<Session> client;
struct Page {string title,key,columns;};
const Page pages[]={
 {"Servers","targets","Server|Interface|Status"},
 {"Sessions","sessions","Target|Duration|User|Type"},
 {"Local users","users","Name|Preemption|Access level"},
 {"IQ modules","modules","Module|State|Port|Firmware|Type|USB"},
 {"Power units","power","Unit|Model|Version|Status|A1|A2|A3|Temp"},
 {"KVM settings","kvm","Setting|Value"},
 {"Virtual media","vm","Setting|Value"},
 {"Firmware","versions","Component|Version"}};
const string roles[]={"User","User Administrator","Appliance Administrator"};
// DSR2161 (legacy / ASMP) management surface — only what firmware 3.0.1.0 exposes.
// Users, power units, KVM/virtual-media settings are hidden (not applicable).
const Page legacy_pages[]={
 {"Targets","ltargets","Target|Port|Power|Session|IQ module"},
 {"IQ modules","lmodules","Module|Port|State|App FW|Boot FW|Hardware"},
 {"Appliance","lappliance","Field|Value"}};
int page=0;
std::vector<string> names;
unsigned legacyPort=1,legacyCascade=0;      // physical target the next legacy viewer opens
std::atomic<bool> legacyCancel{false};
LegacyData legacyData;                        // cached ASMP data backing the legacy pages
inline bool is_legacy(){return family==Family::Legacy;}
inline int page_count(){return family==Family::DellRcs?1:is_legacy()?int(sizeof(legacy_pages)/sizeof(legacy_pages[0])):8;}
inline const Page& active_page(){return is_legacy()?legacy_pages[page]:pages[page];}
wstring wide(const string& s){
    int n=MultiByteToWideChar(CP_UTF8,0,s.data(),s.size(),nullptr,0);
    wstring w(n,0);if(n)MultiByteToWideChar(CP_UTF8,0,s.data(),s.size(),w.data(),n);
    return w;
}
string text(HWND d,int id){
    HWND h=GetDlgItem(d,id);
    wstring w(GetWindowTextLengthW(h)+1,0);
    int n=GetWindowTextW(h,w.data(),w.size());
    string s(WideCharToMultiByte(CP_UTF8,0,w.data(),n,nullptr,0,nullptr,nullptr),0);
    if(n)WideCharToMultiByte(CP_UTF8,0,w.data(),n,s.data(),s.size(),nullptr,nullptr);
    return s;
}
void put(HWND d,int id,const string& s){SetDlgItemTextW(d,id,wide(s).c_str());}
void enable(HWND d,int id,bool on){EnableWindow(GetDlgItem(d,id),on);}
void status(string s){put(window,21,s);}
void controls(){
    for(int i:{10,11,12,13})enable(window,i,!busy&&!online);
    enable(window,14,!busy);
    put(window,14,online?"Sign out":"Sign in");
    for(int i:{16,17,18})enable(window,i,!busy&&online);
    bool leg=is_legacy(),p0=!busy&&online&&page==0;
    ShowWindow(GetDlgItem(window,22),p0?SW_SHOW:SW_HIDE);                                  // Open console / open target
    ShowWindow(GetDlgItem(window,23),p0&&family!=Family::DellRcs?SW_SHOW:SW_HIDE);                                  // Virtual CD (web) / Rename (legacy)
    if(p0)put(window,23,leg?"Rename...":"Virtual CD...");
    for(int i:{19,20})ShowWindow(GetDlgItem(window,i),!busy&&online&&!leg&&page==2?SW_SHOW:SW_HIDE); // user admin: 8030 only
}
void job(string message,Task work,Task finish){
    busy=true;controls();status(message);
    std::thread([work,finish]{
        string error;
        try{work();}catch(const std::exception& e){error=e.what();}
        auto f=new Task([finish,error]{
            busy=false;controls();
            if(error.empty())finish();else status(error+"  Check the switch before retrying.");
        });
        PostMessageW(window,done,0,reinterpret_cast<LPARAM>(f));
    }).detach();
}
void reset(){
    HWND list=GetDlgItem(window,17);
    ListView_DeleteAllItems(list);
    while(ListView_DeleteColumn(list,0)){}
    names.clear();
}
void render(const string& data){
    reset();
    HWND list=GetDlgItem(window,17);
    std::istringstream titles(active_page().columns);
    string field,line;
    int col=0;
    while(std::getline(titles,field,'|')){
        auto w=wide(field);
        LVCOLUMNW column{};column.mask=LVCF_TEXT|LVCF_WIDTH;
        column.pszText=w.data();column.cx=100;
        ListView_InsertColumn(list,col,&column);++col;
    }
    std::istringstream rows(data);
    while(std::getline(rows,line)){
        std::istringstream fields(line);
        int row=names.size(),i=0;
        while(std::getline(fields,field,'\t') && i<col){
            auto w=wide(field);
            if(!i){
                names.push_back(field);
                LVITEMW item{};item.mask=LVIF_TEXT;item.iItem=row;item.pszText=w.data();
                ListView_InsertItem(list,&item);
            }else ListView_SetItemText(list,row,i,w.data());
            ++i;
        }
    }
    RECT r{};GetClientRect(list,&r);
    for(int i=0;i<col;++i){
        ListView_SetColumnWidth(list,i,LVSCW_AUTOSIZE);
        int needed=ListView_GetColumnWidth(list,i)+12;
        ListView_SetColumnWidth(list,i,std::max(needed,std::max(85,int((r.right-24)/col))));
    }
    if(family==Family::DellRcs){status("Dell 2162DS: "+std::to_string(names.size())+" targets.");return;}
    status(active_page().title+"  /  "+std::to_string(names.size())+" rows. Refresh to update. Double-click an idle server to view.");
}
// Format the cached legacy management data as tab-separated rows for the active page.
string legacy_rows(int p){
    std::ostringstream o;
    if(p==0){                                  // Targets (row order == legacyData.targets order)
        for(auto& t:legacyData.targets){
            const char* pw=t.power==2?"On":t.power==1?"Off":"-";
            const char* ss=t.session==2?"Active":t.session==3?"Path blocked":t.session==1?"Idle":"-";
            o<<t.label()<<'\t'<<t.port<<'\t'<<pw<<'\t'<<ss<<'\t'<<t.ripId<<'\n';
        }
    }else if(p==1){                            // IQ modules
        for(auto& m:legacyData.modules)
            o<<(m.eid.empty()?"(port "+std::to_string(m.port)+")":m.eid)<<'\t'<<m.port<<'\t'
             <<(m.online()?"Online":"-")<<'\t'<<m.appVersion<<'\t'<<m.bootVersion<<'\t'<<m.hwVersion<<'\n';
    }else{                                     // Appliance
        auto& a=legacyData.appliance;
        o<<"Name\t"<<a.name<<'\n'<<"Model\t"<<a.model<<'\n'<<"EID\t"<<a.eid<<'\n'
         <<"Firmware\t"<<a.firmware<<'\n'<<"IP address\t"<<a.ip<<'\n'
         <<"Subnet mask\t"<<a.mask<<'\n'<<"Gateway\t"<<a.gateway<<'\n';
    }
    return o.str();
}
string read_page(Session& s,int index){
    if(s.dell)return dell_rows(s);
    string key=pages[index].key;
    if(key=="vm"||key=="kvm")return settings(s.read("settings-"+key),key=="vm");
    View v=key=="power"?View{"view-spcs",0,8}:views.at(key);
    return parse_rows(s.read(v.page),v);
}
void fill_pages(){
    SendDlgItemMessageW(window,16,LB_RESETCONTENT,0,0);
    if(family==Family::DellRcs){SendDlgItemMessageW(window,16,LB_ADDSTRING,0,(LPARAM)L"Servers");return;}
    if(is_legacy())for(auto& p:legacy_pages)SendDlgItemMessageW(window,16,LB_ADDSTRING,0,(LPARAM)wide(p.title).c_str());
    else for(auto& p:pages)SendDlgItemMessageW(window,16,LB_ADDSTRING,0,(LPARAM)wide(p.title).c_str());
}
void refresh(){
    reset();
    if(is_legacy()){                       // re-read the appliance over ASMP
        auto data=std::make_shared<LegacyData>();legacyCancel=false;
        job("Reading switch...",[data]{*data=legacy_fetch(host,pin,legacyUser,legacyPass,legacyCancel);},
            [data]{legacyData=*data;render(legacy_rows(page));});
        return;
    }
    auto rows=std::make_shared<string>();
    job("Reading switch...",[rows]{*rows=read_page(*client,page);},[rows]{render(*rows);});
}
struct Change { Account original,desired;string password;bool remove=false; };
INT_PTR CALLBACK edit(HWND d,UINT msg,WPARAM wp,LPARAM lp){
    if(msg==WM_INITDIALOG){
        SetWindowLongPtrW(d,DWLP_USER,lp);
        auto& a=reinterpret_cast<Change*>(lp)->original;
        put(d,30,a.name);
        for(auto& s:roles)SendDlgItemMessageW(d,31,CB_ADDSTRING,0,(LPARAM)wide(s).c_str());
        for(int i=1;i<=4;++i)SendDlgItemMessageW(d,32,CB_ADDSTRING,0,(LPARAM)std::to_wstring(i).c_str());
        SendDlgItemMessageW(d,31,CB_SETCURSEL,std::stoi(a.role)-1,0);
        SendDlgItemMessageW(d,32,CB_SETCURSEL,std::stoi(a.level)-1,0);
        for(auto& kv:a.options){
            auto i=SendDlgItemMessageW(d,33,LB_ADDSTRING,0,(LPARAM)wide(kv.second).c_str());
            SendDlgItemMessageW(d,33,LB_SETSEL,a.selected.count(kv.first),i);
        }
        bool locked=!a.name.empty() && (!_stricmp(a.name.c_str(),user.c_str())||!_stricmp(a.name.c_str(),"admin"));
        enable(d,30,a.name.empty());
        enable(d,33,a.role=="1");
        enable(d,37,!a.oid.empty());
        if(locked){
            for(int id:{31,32,33,34,35,37,IDOK})enable(d,id,false);
            put(d,36,"Current and built-in administrator accounts are read-only.");
        }
        return TRUE;
    }
    if(msg!=WM_COMMAND)return FALSE;
    int id=LOWORD(wp);
    if(id==IDCANCEL){EndDialog(d,0);return TRUE;}
    if(id==31 && HIWORD(wp)==CBN_SELCHANGE){
        enable(d,33,SendDlgItemMessageW(d,31,CB_GETCURSEL,0,0)==0);return TRUE;
    }
    if(id!=IDOK&&id!=37)return FALSE;
    if(!IsWindowEnabled(GetDlgItem(d,id)))return TRUE;
    auto& c=*reinterpret_cast<Change*>(GetWindowLongPtrW(d,DWLP_USER));
    c.remove=id==37;c.desired=c.original;
    auto& a=c.desired;
    string summary="Delete "+a.name+" from "+host+"?";
    if(!c.remove){
        a.name=text(d,30);c.password=text(d,34);
        if((c.original.name.empty()&&!std::regex_match(a.name,std::regex("[a-zA-Z0-9_.-]{3,16}"))) ||
           ((!c.password.empty()||c.original.name.empty())&&(c.password.size()<3||c.password.size()>16)) ||
           c.password!=text(d,35)){
            MessageBoxW(d,L"Check username and matching passwords (3-16 characters).",L"Avobuck",MB_OK);return TRUE;
        }
        int role=SendDlgItemMessageW(d,31,CB_GETCURSEL,0,0);
        if(role<0||role>2)return TRUE;
        a.role=std::to_string(role+1);
        a.level=std::to_string(SendDlgItemMessageW(d,32,CB_GETCURSEL,0,0)+1);
        a.selected.clear();int i=0;
        string devices;
        for(auto& kv:a.options)if(SendDlgItemMessageW(d,33,LB_GETSEL,i++,0)>0){
            a.selected.insert(kv.first);devices+=kv.second+" ";
        }
        summary="Apply to "+a.name+" on "+host+"?\n"+roles[role]+" / Preemption "+a.level+
            (role?"\nAdministrator access":"\nTargets: "+(devices.empty()?"None":devices))+
            (c.password.empty()?"":"\nNew password requested.");
    }
    if(MessageBoxW(d,wide(summary).c_str(),L"Confirm live change",MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING)==IDYES)
        EndDialog(d,1);
    return TRUE;
}
void details(string name){
    auto c=std::make_shared<Change>();
    job("Reading account...",[c,name]{c->original=account(*client,name);},[c]{
        status("Account list loaded.");
        if(DialogBoxParamW(instance,MAKEINTRESOURCEW(102),window,edit,(LPARAM)c.get())!=1)return;
        auto rows=std::make_shared<string>();
        reset();
        job("Checking and applying changes...",[c,rows]{
            *rows=apply_account(*client,c->original,c->desired,c->password,c->remove);
        },[rows]{render(*rows);status("Account list checked. Password changes cannot be verified here.");});
    });
}
#include "win-view.inc"
INT_PTR CALLBACK rename_dlg(HWND d,UINT msg,WPARAM wp,LPARAM lp){
    if(msg==WM_INITDIALOG){
        SetWindowLongPtrW(d,DWLP_USER,lp);
        put(d,40,*reinterpret_cast<string*>(lp));
        SendDlgItemMessageW(d,40,EM_SETSEL,0,-1);SetFocus(GetDlgItem(d,40));
        return FALSE;
    }
    if(msg==WM_COMMAND){
        int id=LOWORD(wp);
        if(id==IDOK){*reinterpret_cast<string*>(GetWindowLongPtrW(d,DWLP_USER))=text(d,40);EndDialog(d,1);return TRUE;}
        if(id==IDCANCEL){EndDialog(d,0);return TRUE;}
    }
    return FALSE;
}
void rename_target(){
    int n=ListView_GetNextItem(GetDlgItem(window,17),-1,LVNI_SELECTED);
    if(n<0||size_t(n)>=legacyData.targets.size()){status("Select a target first.");return;}
    int index=legacyData.targets[n].index;
    auto name=std::make_shared<string>(legacyData.targets[n].named()?legacyData.targets[n].name:string());
    if(DialogBoxParamW(instance,MAKEINTRESOURCEW(104),window,rename_dlg,(LPARAM)name.get())!=1)return;
    if(name->size()>64){status("Name too long (64 characters maximum).");return;}
    legacyCancel=false;
    auto data=std::make_shared<LegacyData>();
    job("Renaming target...",[index,name,data]{
        legacy_rename(host,pin,legacyUser,legacyPass,index,*name,legacyCancel);
        *data=legacy_fetch(host,pin,legacyUser,legacyPass,legacyCancel);   // re-read to confirm
    },[data]{legacyData=*data;render(legacy_rows(page));status("Target renamed.");});
}
void open_selected(bool media=false){

    if(is_legacy()){                           // DSR2161: open the selected target over AVSP
        int n=ListView_GetNextItem(GetDlgItem(window,17),-1,LVNI_SELECTED);
        if(n<0||size_t(n)>=legacyData.targets.size()){status("Select a target first.");return;}
        auto& t=legacyData.targets[n];
        string target=t.label();
        if(screens.count(target)){ShowWindow(screens[target],SW_RESTORE);SetForegroundWindow(screens[target]);return;}
        if(t.blocked()){status("That target's switch path is busy (all paths in use). Close a session and retry.");return;}
        if(screens.size()>=2){status("This switch supports two simultaneous sessions. Close one first.");return;}
        legacyPort=t.port;legacyCascade=t.channel;
        begin_view(target,pin);
        return;
    }
    int n=ListView_GetNextItem(GetDlgItem(window,17),-1,LVNI_SELECTED);
    if(n<0||size_t(n)>=names.size()){status("Select a server first.");return;}
    string target=names[n];
    if(family==Family::DellRcs && !screens.count(target)){
        wchar_t state[64]{};
        ListView_GetItemText(GetDlgItem(window,17),n,2,state,64);
        if(wstring(state)!=L"Idle"){status("Select an idle Dell server.");return;}
    }
    if(media){
        if(!screens.count(target)){status("Open this server’s console first.");return;}
        auto d=screens.at(target);
        auto s=reinterpret_cast<Screen*>(GetWindowLongPtrW(d,GWLP_USERDATA));
        bool eject=s->viewer.media_active();
        if(!eject&&!s->viewer.can_mount()){status("Virtual CD unavailable. Check the live session and adapter capability.");return;}
        HMENU menu=CreatePopupMenu();
        AppendMenuW(menu,MF_STRING,eject?Eject:Mount,eject?L"Eject ISO":L"Mount ISO...");
        RECT r{};GetWindowRect(GetDlgItem(window,23),&r);
        int action=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,r.left,r.bottom,0,window,nullptr);
        DestroyMenu(menu);
        if(action&&screens.count(target)&&screens.at(target)==d){
            if(IsIconic(d))ShowWindow(d,SW_RESTORE);
            SetForegroundWindow(d);SendMessageW(d,WM_COMMAND,action,0);
        }
        return;
    }
    if(screens.count(target)){ShowWindow(screens[target],SW_RESTORE);SetForegroundWindow(screens[target]);return;}
    auto saved=known(true);
    if(saved.count(host)){begin_view(target,saved.at(host));return;}
    auto key=std::make_shared<string>();
    auto pending=std::make_shared<Ticket>();
    job("Verifying target and console key...",[key,target,pending]{
        if(client->dell)*pending=open_target(*client,target);
        *key=probe_console(host);
    },[key,target,pending]{
        auto note="Trust the console key on "+host+"? Verify before opening.\n\n"+*key+
            "\n\nInput is off until you enable Control. The switch may transmit video unencrypted.";
        status("Waiting for console approval.");
        if(MessageBoxW(window,wide(note).c_str(),L"Avobuck console",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES){
            if(!remember(host,*key,true)){status("Could not save console key.");return;}
            if(client->dell)open_view_window(target,*key,pending);
            else begin_view(target,*key);
        }else status("Cancelled.");
    });
}
void saved_list(){
    SendDlgItemMessageW(window,10,CB_RESETCONTENT,0,0);
    auto all=known();                                   // web / APCP switches
    for(auto& kv:known(true))all.emplace(kv.first,kv.second);  // + legacy (DSR2161) consoles
    for(auto& kv:all)SendDlgItemMessageW(window,10,CB_ADDSTRING,0,(LPARAM)wide(kv.first).c_str());
    put(window,10,host);
}
INT_PTR CALLBACK dialog(HWND d,UINT msg,WPARAM wp,LPARAM lp){
    if(msg==WM_INITDIALOG){
        window=d;SetWindowTextW(window,L"Avobuck | 2162DS - RCS 6");saved_list();
        fill_pages();
        ListView_SetExtendedListViewStyle(GetDlgItem(d,17),LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER);
        controls();status("Enter switch address, inspect its key and verify before signing in.");
        if(lp){
            for(page=0;page<8;++page)render("Sample\tValue\n");
            PostMessageW(d,WM_CLOSE,0,0);
        }
        return TRUE;
    }
    if(msg==done){
        std::unique_ptr<Task> t(reinterpret_cast<Task*>(lp));(*t)();return TRUE;
    }
    if(msg==WM_CLOSE || (msg==WM_COMMAND&&LOWORD(wp)==IDCANCEL)){
        if(!screens.empty())status("Close the console windows before exiting.");
        else if(!busy)EndDialog(d,0);
        else status("Waiting for switch request. Close again after it completes.");
        return TRUE;
    }
    if(msg==WM_NOTIFY&&online&&!busy&&page==0){
        auto header=reinterpret_cast<NMHDR*>(lp);
        if(header->idFrom==17&&header->code==NM_DBLCLK&&reinterpret_cast<NMITEMACTIVATE*>(lp)->iItem>=0){
            open_selected();return TRUE;
        }
    }
    if(msg!=WM_COMMAND||busy)return FALSE;
    int id=LOWORD(wp);
    if(id==10 && HIWORD(wp)==CBN_SELCHANGE){
        int i=SendDlgItemMessageW(d,10,CB_GETCURSEL,0,0);
        wchar_t buf[256]{};
        if(i<0 || SendDlgItemMessageW(d,10,CB_GETLBTEXTLEN,i,0)>253)return TRUE;
        SendDlgItemMessageW(d,10,CB_GETLBTEXT,i,(LPARAM)buf);
        SetDlgItemTextW(d,10,buf);
        PostMessageW(d,WM_COMMAND,11,0);return TRUE;
    }
    if(id==11){
        host=text(d,10);pin.clear();put(d,15,"");
        job("Detecting console...",[]{auto d=dsr::detect(host);family=d.family;model=d.model;pin=d.pin;},[]{
            if(family==Family::DellRcs){
                put(window,15,pin);
                status("Dell 2162DS detected. Verify the displayed server key before signing in.");
                return;
            }
            put(window,15,pin);status(model+" detected ("+(family==Family::Legacy?"legacy AVSP":"web / APCP")+
                "). Verify this key with a trusted copy before signing in.");
        });
    }else if(id==14){
        if(online){
            if(!screens.empty()){status("Close console windows before signing out.");return TRUE;}
            job("Signing out...",[]{client.reset();},[]{
                online=false;reset();controls();status("Signed out.");
            });return TRUE;
        }
        if(pin.empty()||host!=text(d,10)){status("Inspect this address first.");return TRUE;}
        user=text(d,12);string pw=text(d,13);
        if(family==Family::Legacy){
            // DSR2161: Admin/blank on a reset unit. No web session — the target list,
            // IQ modules and appliance info come over ASMP (see legacy_fetch).
            legacyUser=user.empty()?"Admin":user; legacyPass=pw;
            put(d,13,"");page=0;legacyCancel=false;
            auto data=std::make_shared<LegacyData>();
            job("Connecting to switch...",[data]{*data=legacy_fetch(host,pin,legacyUser,legacyPass,legacyCancel);},[data]{
                legacyData=*data;remember(host,pin,true);saved_list();online=true;fill_pages();controls();
                SendDlgItemMessageW(window,16,LB_SETCURSEL,0,0);render(legacy_rows(0));put(window,10,host);
                status(legacyData.appliance.label()+" — "+std::to_string(legacyData.targets.size())+
                       " targets. Double-click an idle target to open.");
            });
            return TRUE;
        }
        if(user.empty()||pw.empty()){status("Enter your username and password.");return TRUE;}
        put(d,13,"");page=0;
        auto rows=std::make_shared<string>();
        auto warning=std::make_shared<string>();
        job("Connecting...",[rows,pw,warning]{
            auto s=std::make_unique<Session>(host,pin);
            s->dell=family==Family::DellRcs;
            if(s->dell && known().count(host) && known().at(host)!=pin)throw std::runtime_error("Saved server key changed.");
            s->login(user,pw);
            try{*rows=read_page(*s,0);}
            catch(const std::runtime_error& e){
                if(!s->dell||!s->dellHomeConfirmed)throw;
                *warning=e.what();
            }
            client=std::move(s);
        },[rows,warning]{
            remember(host,pin);saved_list();online=true;fill_pages();controls();SendDlgItemMessageW(window,16,LB_SETCURSEL,0,0);render(*rows);
            if(!warning->empty())status(*warning);
        });
    }else if(online){
        if(id==16&&HIWORD(wp)==LBN_SELCHANGE){
            int n=SendDlgItemMessageW(d,16,LB_GETCURSEL,0,0);
            if(n>=0&&n<page_count()){page=n;
                if(is_legacy()){render(legacy_rows(page));controls();}   // cached, no re-read
                else refresh();}
        }else if(id==18)refresh();
        else if(page==0&&id==22)open_selected(false);
        else if(page==0&&id==23){if(is_legacy())rename_target();else open_selected(true);}
        else if(!is_legacy()&&page==2&&id==19)details("");
        else if(!is_legacy()&&page==2&&id==20){
            int n=ListView_GetNextItem(GetDlgItem(d,17),-1,LVNI_SELECTED);
            if(n>=0&&size_t(n)<names.size())details(names[n]);
            else status("Select a user first.");
        }
    }
    return FALSE;
}
}
int WINAPI WinMain(HINSTANCE h,HINSTANCE,LPSTR args,int){
    instance=h;
    INITCOMMONCONTROLSEX init{sizeof(init),ICC_LISTVIEW_CLASSES};
    if(!InitCommonControlsEx(&init)||curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 1;
    auto r=DialogBoxParamW(h,MAKEINTRESOURCEW(101),nullptr,dialog,string(args)=="--check");
    client.reset();curl_global_cleanup();
    return r==0?0:2;
}
