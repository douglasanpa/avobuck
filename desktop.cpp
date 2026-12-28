#include "console_select.hpp"
#include <csignal>
#include <gtk/gtk.h>
#include <functional>
#include <sstream>
#include <thread>
using namespace dsr;
using Fn=std::function<void()>;
using Rows=std::vector<std::vector<string>>;
namespace {
GtkWidget *win,*layout,*nav,*mainbox,*status,*spinner;
GMainLoop* loop;
std::unique_ptr<Session> session;
string host,user,pin,current,model;
Family family=Family::Web;              // chosen by detect(); drives the client
string legacyUser="Admin",legacyPass;   // DSR2161 appliance credentials (no web session)
unsigned accumulate=1;                  // frame-overlay depth for weak-ADC legacy video
unsigned legacyPort=1,legacyCascade=0;  // physical target the next legacy viewer opens
std::atomic<bool> legacyCancel{false};
LegacyData legacyData;                   // cached ASMP data backing the legacy pages
bool busy=false;
// Legacy targets are physical ports labelled "Port N".
inline unsigned legacy_port(const string& target){
    auto n=target.find_last_not_of("0123456789");
    unsigned p=(n!=string::npos&&n+1<target.size())?std::stoul(target.substr(n+1)):0;
    return p?p:1;
}
std::map<string,Rows> cache;
struct Panel { string id,title,columns; };
const std::vector<Panel> panels={
    {"home","Overview",""},{"targets","Servers","Target|Interface|Status"},
    {"sessions","Sessions","Target|Duration|User|Type"},
    {"users","Local users","Account|Preemption|Access level"},
    {"modules","IQ modules","Module ID|Status|Port|Firmware|Interface|USB"},
    {"power","Power units","Name|Model|Version|Status|A1|A2|A3|Temp"},
    {"kvm","KVM settings","Setting|Value"},{"vm","Virtual media","Setting|Value"},
    {"versions","Firmware","Component|Version"}};
void show(string key,bool refresh=false);
void login();
void legacy_connected();
void legacy_show(string key,bool refresh=false);
void console_closed();
void edit(string name);
void message(string s){gtk_label_set_text(GTK_LABEL(status),s.c_str());}
void clear(GtkWidget* b){while(auto child=gtk_widget_get_first_child(b))gtk_box_remove(GTK_BOX(b),child);}
GtkWidget* add(GtkWidget* p,GtkWidget* w,const char* cls=""){
    if(p)gtk_box_append(GTK_BOX(p),w);
    if(*cls)gtk_widget_add_css_class(w,cls);
    return w;
}
GtkWidget* box(GtkWidget* p,bool row=false,int gap=12,const char* cls=""){
    return add(p,gtk_box_new(row?GTK_ORIENTATION_HORIZONTAL:GTK_ORIENTATION_VERTICAL,gap),cls);
}
GtkWidget* label(GtkWidget* p,string text,const char* cls=""){
    auto l=add(p,gtk_label_new(text.c_str()),cls);
    gtk_label_set_xalign(GTK_LABEL(l),0);
    gtk_label_set_wrap(GTK_LABEL(l),TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(l),PANGO_WRAP_WORD_CHAR);
    return l;
}
GtkWidget* fill(GtkWidget* w){gtk_widget_set_hexpand(w,TRUE);return w;}
GtkWidget* button(GtkWidget* p,string text,Fn call,const char* cls=""){
    auto b=add(p,gtk_button_new_with_label(text.c_str()),cls);
    g_signal_connect_data(b,"clicked",G_CALLBACK(+[](GtkButton*,gpointer data){
        auto f=*static_cast<Fn*>(data);
        if(!busy) f();
    }),new Fn(std::move(call)),+[](gpointer d,GClosure*){delete static_cast<Fn*>(d);},G_CONNECT_DEFAULT);
    return b;
}
GtkWidget* entry(GtkWidget* p,string title,bool secret=false,string val=""){
    label(p,title,"caption");
    auto w=add(p,gtk_entry_new());
    gtk_entry_set_visibility(GTK_ENTRY(w),!secret);
    gtk_editable_set_text(GTK_EDITABLE(w),val.c_str());
    return w;
}
string value(GtkWidget* w){return gtk_editable_get_text(GTK_EDITABLE(w));}
void working(bool on){
    busy=on;
    gtk_widget_set_sensitive(layout,!on);
    gtk_spinner_set_spinning(GTK_SPINNER(spinner),on);
}
void run(string title,Fn task,Fn finish){
    working(true); message(title);
    std::thread([task,finish]{
        string err;
        try{task();}catch(const std::exception& e){err=e.what();}
        auto done=new Fn([finish,err]{
            working(false);message(err);
            if(err.empty())finish();
        });
        g_idle_add(+[](gpointer arg)->gboolean{
            std::unique_ptr<Fn> f(static_cast<Fn*>(arg));(*f)();return G_SOURCE_REMOVE;
        },done);
    }).detach();
}
Rows split(const string& body){
    Rows rows; std::istringstream in(body);string line;
    while(std::getline(in,line)){
        std::istringstream fields(line+"\t");string field;rows.emplace_back();
        while(std::getline(fields,field,'\t'))rows.back().push_back(field);
    }
    return rows;
}
void load(string key){
    string data;
    if(session->dell)data=dell_rows(*session);
    else if(key=="kvm"||key=="vm")data=settings(session->read("settings-"+key),key=="vm");
    else {
        View view=key=="power"?View{"view-spcs",0,8}:views.at(key);
        data=parse_rows(session->read(view.page),view);
    }
    cache[key]=split(data);
}
#include "gtk-view.inc"
// --- DSR2161 (legacy / ASMP) management: functionally equivalent to the Win32
// client. Three pages — Targets, IQ modules, Appliance — from one ASMP fetch.
// Users / power / virtual-media are not applicable on this generation and absent.
void legacy_open(Target t){
    string target=t.label();
    if(screens.count(target)){gtk_window_present(GTK_WINDOW(screens.at(target)->window));return;}
    if(t.blocked()){message("That target's switch path is busy (all paths in use). Close a session and retry.");return;}
    if(screens.size()>=2){message("This switch supports two simultaneous sessions. Close one first.");return;}
    legacyPort=t.port;legacyCascade=t.channel;
    launch_view(target,pin);
}
void legacy_rename_dialog(Target t){
    auto dlg=gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(dlg),"Rename target");
    gtk_window_set_modal(GTK_WINDOW(dlg),TRUE);
    gtk_window_set_transient_for(GTK_WINDOW(dlg),GTK_WINDOW(win));
    gtk_window_set_default_size(GTK_WINDOW(dlg),340,-1);
    auto b=box(nullptr,false,10,"card");
    gtk_widget_set_margin_top(b,14);gtk_widget_set_margin_bottom(b,14);
    gtk_widget_set_margin_start(b,14);gtk_widget_set_margin_end(b,14);
    gtk_window_set_child(GTK_WINDOW(dlg),b);
    label(b,"Target name (leave blank to clear)","caption");
    auto e=add(b,gtk_entry_new());
    gtk_editable_set_text(GTK_EDITABLE(e),t.named()?t.name.c_str():"");
    auto rowb=box(b,true);int index=t.index;
    button(rowb,"Rename",[dlg,e,index]{
        string name=value(e);gtk_window_destroy(GTK_WINDOW(dlg));
        if(name.size()>64){message("Name too long (64 characters maximum).");return;}
        run("Renaming target…",[index,name]{
            legacy_rename(host,pin,legacyUser,legacyPass,index,name,legacyCancel);
            legacyData=legacy_fetch(host,pin,legacyUser,legacyPass,legacyCancel);   // re-read to confirm
        },[]{legacy_show("targets");});
    },"accent");
    button(rowb,"Cancel",[dlg]{gtk_window_destroy(GTK_WINDOW(dlg));});
    gtk_window_present(GTK_WINDOW(dlg));
}
void legacy_render(string key){
    clear(mainbox);current=key;
    int i=0;
    for(auto w=gtk_widget_get_first_child(nav);w;w=gtk_widget_get_next_sibling(w),++i){
        // nav order: brand(0) sub(1) Targets(2) IQ(3) Appliance(4) Sign out(5)
        const char* ids[]={"","","targets","modules","appliance"};
        if(i>=2&&i<5&&key==ids[i])gtk_widget_add_css_class(w,"active");
        else gtk_widget_remove_css_class(w,"active");
    }
    auto bar=box(mainbox,true);
    const char* titles[]={"Targets","IQ modules","Appliance"};
    int pageIdx=key=="modules"?1:key=="appliance"?2:0;
    fill(label(bar,titles[pageIdx],"title"));
    button(bar,"Refresh",[key]{legacy_show(key,true);});
    if(key=="targets"){
        if(legacyData.targets.empty()){label(mainbox,"No targets reported by the switch.","card");}
        else{
            auto grid=add(mainbox,gtk_grid_new(),"card");
            gtk_grid_set_column_spacing(GTK_GRID(grid),15);gtk_grid_set_row_spacing(GTK_GRID(grid),12);
            const char* hdr[]={"Target","Port","Power","Session","IQ module"};
            for(int j=0;j<5;++j)gtk_grid_attach(GTK_GRID(grid),fill(label(nullptr,hdr[j],"caption")),j,0,1,1);
            int n=0;
            for(auto& t:legacyData.targets){
                ++n;
                string pw=t.power==2?"On":t.power==1?"Off":"-";
                string ss=t.session==2?"Active":t.session==3?"Path blocked":t.session==1?"Idle":"-";
                string cells[]={t.label(),std::to_string(t.port),pw,ss,t.ripId};
                for(int j=0;j<5;++j){
                    auto w=label(nullptr,cells[j],j==0?"cell":t.powered()&&j==2?"good":"cell");
                    gtk_label_set_selectable(GTK_LABEL(w),TRUE);
                    gtk_grid_attach(GTK_GRID(grid),fill(w),j,n,1,1);
                }
                gtk_grid_attach(GTK_GRID(grid),button(nullptr,screens.count(t.label())?"Show":"View",
                    [t]{legacy_open(t);},"accent"),5,n,1,1);
                gtk_grid_attach(GTK_GRID(grid),button(nullptr,"Rename",[t]{legacy_rename_dialog(t);}),6,n,1,1);
            }
        }
        label(mainbox,"Open an idle target. F12 toggles control, F11 toggles full screen. Two sessions max.","muted");
    }else if(key=="modules"){
        if(legacyData.modules.empty()){label(mainbox,"No IQ modules reported.","card");}
        else{
            auto grid=add(mainbox,gtk_grid_new(),"card");
            gtk_grid_set_column_spacing(GTK_GRID(grid),15);gtk_grid_set_row_spacing(GTK_GRID(grid),12);
            const char* hdr[]={"Module","Port","State","App FW","Boot FW","Hardware"};
            for(int j=0;j<6;++j)gtk_grid_attach(GTK_GRID(grid),fill(label(nullptr,hdr[j],"caption")),j,0,1,1);
            int n=0;
            for(auto& m:legacyData.modules){
                ++n;
                string cells[]={m.eid.empty()?("(port "+std::to_string(m.port)+")"):m.eid,
                    std::to_string(m.port),m.online()?"Online":"Offline",m.appVersion,m.bootVersion,m.hwVersion};
                for(int j=0;j<6;++j){
                    auto w=label(nullptr,cells[j],j==0?"cell":m.online()&&j==2?"good":j==2?"muted":"cell");
                    gtk_label_set_selectable(GTK_LABEL(w),TRUE);
                    gtk_grid_attach(GTK_GRID(grid),fill(w),j,n,1,1);
                }
            }
        }
    }else{
        auto& a=legacyData.appliance;
        auto grid=add(mainbox,gtk_grid_new(),"card");
        gtk_grid_set_column_spacing(GTK_GRID(grid),15);gtk_grid_set_row_spacing(GTK_GRID(grid),12);
        std::pair<const char*,string> fields[]={{"Name",a.name},{"Model",a.model},{"EID",a.eid},
            {"Firmware",a.firmware},{"IP address",a.ip},{"Subnet mask",a.mask},{"Gateway",a.gateway}};
        int n=0;
        for(auto& f:fields){
            gtk_grid_attach(GTK_GRID(grid),fill(label(nullptr,f.first,"caption")),0,n,1,1);
            auto w=label(nullptr,f.second,"cell");gtk_label_set_selectable(GTK_LABEL(w),TRUE);
            gtk_grid_attach(GTK_GRID(grid),fill(w),1,n,1,1);++n;
        }
    }
    message(host+"   /   "+legacyData.appliance.label()+"     •     Snapshot loaded. Refresh to update.");
}
void legacy_show(string key,bool refresh){
    current=key;
    if(!refresh && !legacyData.targets.empty()){legacy_render(key);return;}
    run("Reading switch…",[]{legacyData=legacy_fetch(host,pin,legacyUser,legacyPass,legacyCancel);},
        [key]{legacy_render(key);});
}
void legacy_connected(){
    remember(host,pin,true);
    clear(nav);
    label(nav,"AVOBUCK","brand");label(nav,model.c_str(),"sub");
    button(nav,"Targets",[]{legacy_show("targets");});
    button(nav,"IQ modules",[]{legacy_show("modules");});
    button(nav,"Appliance",[]{legacy_show("appliance");});
    button(nav,"Sign out",[]{if(!screens.empty()){message("Close the consoles first.");return;}login();});
    legacyData=LegacyData{};
    legacy_show("targets",true);
}
void console_closed(){
    if(family==Family::Legacy){
        if(!busy&&(current=="targets"||current=="modules"||current=="appliance"))legacy_show(current,true);
        return;
    }
    cache.erase("targets");
    if(!busy&&(current=="targets"||current=="home"))show(current,true);
}
void open_server(string name){

    auto saved=known(true);
    if(saved.count(host)){launch_view(name,saved.at(host));return;}
    auto key=std::make_shared<string>();
    auto pending=std::make_shared<Ticket>();
    run("Verifying target and console key…",[key,name,pending]{
        if(session->dell)*pending=open_target(*session,name);
        *key=probe_console(host);
    },[=]{
        clear(mainbox);
        label(mainbox,"Verify the console key","title");
        label(mainbox,host+"  /  "+name,"heading");
        gtk_label_set_selectable(GTK_LABEL(label(mainbox,*key,"card")),TRUE);
        label(mainbox,"The console has a separate key. Verify it before continuing. The switch may send unencrypted video.","muted");
        button(mainbox,"Save key and view console",[=]{
            if(!remember(host,*key,true)){message("Could not save console key.");return;}
            if(session->dell)open_window(name,*key,pending);
            else launch_view(name,*key);
        },"accent");
        button(mainbox,"Cancel",[]{show(current);});
    });
}
void table(GtkWidget* parent,string cols,const Rows& rows,bool accounts=false){
    if(rows.empty()){ label(parent,"No active sessions.","card");return; }
    std::replace(cols.begin(),cols.end(),'|','\t');
    auto headers=split(cols)[0];
    auto grid=add(parent,gtk_grid_new(),"card");
    gtk_grid_set_column_spacing(GTK_GRID(grid),15);
    gtk_grid_set_row_spacing(GTK_GRID(grid),14);
    auto row=[&](int n,const std::vector<string>& items){
        for(size_t j=0;j<items.size();++j){
            auto s=items[j];
            bool online=s=="Online"||s=="Idle";
            auto w=label(nullptr,s,n==0?"caption":online?"good":s=="No Power"||s=="Offline"?"muted":"cell");
            gtk_label_set_selectable(GTK_LABEL(w),n>0);
            gtk_grid_attach(GTK_GRID(grid),fill(w),j,n,1,1);
        }
        if(n>0 && cols.find("Target\tInterface")==0 && items.size()==3 && (items[2]=="Idle"||screens.count(items[0]))){
            auto b=button(nullptr,screens.count(items[0])?"Show console":"View console",[name=items[0]]{open_server(name);},"accent");
            gtk_grid_attach(GTK_GRID(grid),b,headers.size(),n,1,1);
        }
        if(n>0 && (!session || !session->dell) && cols.find("Target\tInterface")==0 && !items.empty() && screens.count(items[0])){
            auto cd=gtk_menu_button_new();
            gtk_menu_button_set_label(GTK_MENU_BUTTON(cd),"Virtual CD");
            auto popup=gtk_popover_new();
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(cd),popup);
            auto choices=box(nullptr,false,2);
            gtk_popover_set_child(GTK_POPOVER(popup),choices);
            for(bool eject:{false,true})button(choices,eject?"Eject ISO":"Mount ISO…",[name=items[0],popup,eject]{
                gtk_popover_popdown(GTK_POPOVER(popup));
                if(!screens.count(name))return;
                auto v=screens.at(name);
                if(v->chooser)return;
                if(eject){
                    if(v->viewer.media_active())v->viewer.media_detach();
                    else message("No active virtual CD on "+name);
                }else if(v->viewer.media_active())message("Eject the existing ISO first.");
                else if(!v->viewer.can_mount())message("Virtual CD unavailable. Check the live session and adapter capability.");
                else {gtk_window_present(GTK_WINDOW(v->window));v->iso();}
            });
            gtk_grid_attach(GTK_GRID(grid),cd,headers.size()+1,n,1,1);
        }
        if(accounts && n>0){
            auto b=button(nullptr,"Details",[name=items[0]]{edit(name);});
            gtk_grid_attach(GTK_GRID(grid),b,headers.size(),n,1,1);
        }
    };
    row(0,headers);int n=0;
    for(auto& r:rows)row(++n,r);
}
void render(string key){
    clear(mainbox);current=key;
    auto bar=box(mainbox,true);
    for(auto& p:panels)if(p.id==key)fill(label(bar,p.title,"title"));
    if(key=="users")button(bar,"Add user",[]{edit("");},"accent");
    button(bar,"Refresh",[key]{show(key,true);});
    int i=0;
    for(auto w=gtk_widget_get_first_child(nav);w;w=gtk_widget_get_next_sibling(w),++i){
        if(i>=2 && i<int(panels.size())+2 && panels[i-2].id==key)gtk_widget_add_css_class(w,"active");
        else gtk_widget_remove_css_class(w,"active");
    }
    if(key=="home"){
        auto& rows=cache.at("targets");
        int idle=0,used=0;
        for(auto& r:rows){idle+=r[2]=="Idle";used+=r[2]=="In Use";}
        auto strip=box(mainbox,true);
        for(auto item:std::vector<std::pair<string,int>>{{"Servers",int(rows.size())},{"Idle",idle},{"In use",used}}){
            auto card=fill(box(strip,false,4,"card"));
            label(card,item.first,"caption");label(card,std::to_string(item.second),"title");
        }
        label(mainbox,"Server inventory","heading");
        table(mainbox,panels[1].columns,rows);
        label(mainbox,"Open an idle server. F12 toggles control and F11 toggles full screen.","muted");
    } else {
        for(auto& p:panels)if(p.id==key)table(mainbox,p.columns,cache.at(key),key=="users");
        if(key=="power")label(mainbox,"Read-only inventory. Phase currents are in amps.","muted");
        if(key=="users")label(mainbox,"Account writes are experimental. Review changes before applying.","muted");
    }
    message(host+"   /   "+user+"     •     Snapshot loaded. Refresh to update.");
}
void show(string key,bool refresh){
    string data=key=="home"?"targets":key;
    if(!refresh && cache.count(data)){render(key);return;}
    run("Reading switch…",[data]{load(data);},[key]{render(key);});
}
void connected(){
    remember(host,pin);
    clear(nav);
    label(nav,"AVOBUCK","brand");label(nav,host,"sub");
    for(auto p:panels)if(!session->dell||string(p.id)=="targets")button(nav,p.title,[p]{show(p.id);});
    button(nav,"Sign out",[]{if(!screens.empty()){message("Close the consoles first.");return;}run("Signing out…",[]{session.reset();},login);});
    render(session->dell?"targets":"home");
}
void login(){
    clear(nav);clear(mainbox);cache.clear();pin.clear();
    label(nav,"AVOBUCK","brand");label(nav,"DSR manager","sub");
    label(mainbox,"Connect to a switch","title");
    label(mainbox,"Enter a DSR hostname or IP address. Credentials stay in memory.","muted");
    auto card=box(mainbox,false,10,"card");
    auto address=entry(card,"Switch address",false,host);
    auto saved=known();                                     // web / APCP switches
    for(auto& kv:known(true))saved.emplace(kv.first,kv.second);  // + legacy (DSR2161) consoles
    auto controls=box(card);
    auto detect=
    button(card,"Detect KVM",[=]{
        host=value(address);clear(controls);
        run("Detecting console…",[]{auto d=dsr::detect(host);family=d.family;model=d.model;pin=d.pin;},[=]{

            bool legacy=family==Family::Legacy;
            label(controls,model+" detected ("+(legacy?"legacy AVSP":family==Family::DellRcs?"Dell RCS":"web / APCP")+
                "). Verify this key against a trusted copy before signing in.","caption");
            gtk_label_set_selectable(GTK_LABEL(label(controls,pin.c_str(),"cell")),TRUE);
            auto name=entry(controls,"Username",false,legacy?legacyUser:user);
            auto pass=entry(controls,"Password",true);
            button(controls,legacy?"Remember switch and open ports":"Remember switch and sign in",[=]{
                if(value(address)!=host){message("Address changed. Detect the switch again.");return;}
                if(legacy){
                    legacyUser=value(name);legacyPass=value(pass);
                    if(legacyUser.empty()){message("Enter the appliance username (Admin on a reset unit).");return;}
                    if(!remember(host,pin,true)){message("Could not save console key.");return;}
                    legacy_connected();
                    return;
                }
                user=value(name);auto pw=value(pass);
                if(user.empty()||pw.empty()){message("Enter your credentials.");return;}
                gtk_editable_set_text(GTK_EDITABLE(pass),"");
                run("Signing in and reading servers…",[pw]{
                    session=std::make_unique<Session>(host,pin);
                    session->dell=family==Family::DellRcs;
                    if(session->dell && known().count(host) && known().at(host)!=pin){session.reset();throw std::runtime_error("Saved server key changed.");}
                    try {session->login(user,pw);load("targets");}catch(...){session.reset();throw;}
                },connected);
            },"accent");
            gtk_widget_grab_focus((legacy?legacyUser:user).empty()?name:pass);
        });
    },"accent");
    if(!saved.empty())label(nav,"Saved switches","sub");
    for(auto& pair:saved)button(nav,pair.first,[address,detect,h=pair.first]{
        gtk_editable_set_text(GTK_EDITABLE(address),h.c_str());
        g_signal_emit_by_name(detect,"clicked");
    });
    message("Java-free management   /   HTTPS with public key pinning");
}
const char* roles[]={"User","User Administrator","Appliance Administrator",nullptr};
const char* levels[]={"1","2","3","4",nullptr};
void editor(Account before){
    clear(mainbox);
    bool create=before.name.empty();
    auto bar=box(mainbox,true);fill(label(bar,create?"New local user":"Account details","title"));
    button(bar,"Back",[]{show("users");});
    auto fields=box(mainbox,false,9,"card");
    auto name=entry(fields,"Username",false,before.name);
    gtk_editable_set_editable(GTK_EDITABLE(name),create);
    label(fields,"Access level","caption");
    auto role=add(fields,gtk_drop_down_new_from_strings(roles));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(role),std::stoi(before.role)-1);
    label(fields,"Preemption level","caption");
    auto level=add(fields,gtk_drop_down_new_from_strings(levels));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(level),std::stoi(before.level)-1);
    auto devices=box(fields,false,3);
    label(devices,"Allowed targets for the User role","caption");
    std::map<string,GtkWidget*> checks;
    for(auto& [id,title]:before.options){
        auto c=add(devices,gtk_check_button_new_with_label(title.c_str()));checks[id]=c;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(c),before.selected.count(id));
    }
    auto update=+[](GtkDropDown* d,GParamSpec*,gpointer w){
        gtk_widget_set_visible(GTK_WIDGET(w),gtk_drop_down_get_selected(d)==0);
    };
    g_signal_connect(role,"notify::selected",G_CALLBACK(update),devices);
    update(GTK_DROP_DOWN(role),nullptr,devices);
    if(!create && (g_ascii_strcasecmp(before.name.c_str(),user.c_str())==0 ||
        g_ascii_strcasecmp(before.name.c_str(),"admin")==0)){
        gtk_widget_set_sensitive(fields,FALSE);
        label(mainbox,"Current and built-in administrator accounts are read-only here.","muted");return;
    }
    auto pw=entry(fields,create?"Password":"New password (leave blank to keep current)",true);
    auto confirmation=entry(fields,"Confirm new password",true);
    auto actions=box(mainbox,true);
    auto review=[=](bool remove){
        Account next=before;
        next.name=value(name);
        next.role=std::to_string(gtk_drop_down_get_selected(GTK_DROP_DOWN(role))+1);
        next.level=std::to_string(gtk_drop_down_get_selected(GTK_DROP_DOWN(level))+1);
        next.selected.clear();
        string targets;
        for(auto& [id,c]:checks)if(gtk_check_button_get_active(GTK_CHECK_BUTTON(c))){
            next.selected.insert(id);targets+=(targets.empty()?"":", ")+before.options.at(id);
        }
        string password=value(pw);
        if(remove){next=before;password.clear();}
        else if((create && !std::regex_match(next.name,std::regex("[A-Za-z0-9_.-]{3,16}"))) ||
            ((create||!password.empty())&&(password.size()<3||password.size()>16))||password!=value(confirmation)){
            message("Check username, matching passwords and 3–16 character limits.");return;
        }
        clear(mainbox);
        label(mainbox,remove?"Review deletion":"Review account change","title");
        auto summary=box(mainbox,false,12,"card");
        label(summary,host+"   /   "+next.name,"heading");
        if(!remove){
            label(summary,string("Access level: ")+roles[std::stoi(next.role)-1]);
            label(summary,"Preemption level: "+next.level);
            label(summary,next.role=="1"?"Targets: "+(targets.empty()?"None":targets):"Administrator privileges apply across the switch.");
            label(summary,password.empty()?"No password change requested.":"A new password will be submitted.");
        }
        label(summary,"Experimental write. This affects the live switch. Verify the result before making further changes.","muted");
        auto line=box(mainbox,true);
        button(line,"Cancel",[]{show("users");});
        button(line,remove?"Delete account":create?"Create account":"Apply changes",[=]{
            clear(mainbox);
            label(mainbox,"Checking account state…","heading");
            button(mainbox,"Refresh users",[]{show("users",true);});
            cache.erase("users");
            run("Submitting once. If interrupted, check the switch before retrying.",[=]{
                cache["users"]=split(apply_account(*session,before,next,password,remove));
            },[]{
                render("users");message("Account list checked. Password changes cannot be verified here.");
            });
        },remove?"danger":"accent");
    };
    button(actions,"Review changes",[review]{review(false);},"accent");
    if(!create && !before.oid.empty())button(actions,"Review deletion",[review]{review(true);},"danger");
}
void edit(string name){
    auto a=std::make_shared<Account>();
    run("Reading account permissions…",[a,name]{*a=account(*session,name);},[a]{editor(*a);});
}
}
int main(int argc,char** argv){
    std::signal(SIGPIPE,SIG_IGN);
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK)return 1;
    if(!gtk_init_check())return 2;
    loop=g_main_loop_new(nullptr,FALSE);
    auto css=gtk_css_provider_new();
    gtk_css_provider_load_from_data(css,R"(
    window {background:#f2f5f8;color:#182941;font:15px sans-serif;}
    .nav {background:#14283e;padding:22px 14px;color:white;}
    .brand {font-size:21px;font-weight:800;letter-spacing:3px;color:#61e0ce;margin:0 10px;}
    .sub {color:#c6d8e6;margin:0 10px 16px;}
    button {border-radius:7px;padding:8px 15px;background:white;color:#233953;border:1px solid #ced9e1;box-shadow:none;text-shadow:none;}
    button:hover {background:#e0eaf1;}
    .nav button {background:transparent;color:#dbe6f0;border:none;}
    .nav button:hover,.nav button.active {background:#26506a;color:white;}
    button.accent {background:#08766e;color:white;border:none;}
    button.accent:hover {background:#075e58;}
    button.danger {color:#a92c35;}
    .macro-list {background:#14283e;padding:5px;margin-left:5px;border-radius:0 0 7px 7px;}
    .viewerbar {background:#14283e;padding:4px 6px;}
    .viewerbar button {min-height:24px;padding:2px 9px;font-size:13px;border-radius:5px;}
    button.disconnect {background:#902e3a;color:white;font-weight:bold;text-shadow:none;}
    button.disconnect:hover {background:#76232f;}
    button.take {background:#087e75;color:white;font-weight:bold;margin-right:6px;text-shadow:none;}
    button.take:hover {background:#065e58;}
    button.take.release {background:#bd343e;}
    button.take.release:hover {background:#91242c;}
    button.take:disabled {background:#4a5b6c;}
    entry {background:white;color:#182941;padding:6px;}
    .page {padding:30px;}
    .card {background:white;padding:20px;border:1px solid #dee6ec;border-radius:12px;}
    .title {font-size:26px;font-weight:700;}
    .heading {font-size:18px;font-weight:600;}
    .caption {font-size:13px;font-weight:600;color:#445e77;}
    .muted {color:#50667c;}
    .good {color:#08766e;font-weight:bold;}
    .foot {background:#e2eaf0;color:#243d56;padding:9px 18px;font-size:13px;}
    )",-1);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),GTK_STYLE_PROVIDER(css),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    win=gtk_window_new();gtk_window_set_title(GTK_WINDOW(win),"Avobuck  /  DSR Manager");
    gtk_window_set_default_size(GTK_WINDOW(win),1040,740);
    auto root=box(nullptr,false,0);
    gtk_window_set_child(GTK_WINDOW(win),root);
    layout=box(root,true,0);gtk_widget_set_vexpand(layout,TRUE);
    nav=box(layout,false,5,"nav");gtk_widget_set_size_request(nav,185,-1);
    auto scroll=fill(add(layout,gtk_scrolled_window_new()));
    mainbox=box(nullptr,false,18,"page");gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll),mainbox);
    auto foot=box(root,true,8,"foot");
    spinner=add(foot,gtk_spinner_new());status=fill(label(foot,""));
    g_signal_connect(win,"close-request",G_CALLBACK(+[](GtkWindow*,gpointer)->gboolean{
        if(!screens.empty())message("Close the consoles first.");
        else if(!busy)g_main_loop_quit(loop);
        else message("Waiting for switch request to finish before closing. Please close again when ready.");
        return TRUE;
    }),nullptr);
    login();gtk_window_present(GTK_WINDOW(win));
    if(argc==2 && string(argv[1])=="--check"){
        cache["targets"]={{"Example","USB","Idle"}};connected();
        for(auto& p:panels){cache[p.id];render(p.id);}
        editor(Account{});login();
        g_timeout_add(500,+[](gpointer)->gboolean{g_main_loop_quit(loop);return G_SOURCE_REMOVE;},nullptr);
    }
    g_main_loop_run(loop);
    session.reset();gtk_window_destroy(GTK_WINDOW(win));
    g_main_loop_unref(loop);g_object_unref(css);curl_global_cleanup();return 0;
}
