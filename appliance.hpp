#pragma once
#include "session.hpp"
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <algorithm>
#include <set>
#include <sstream>
#include <cctype>

namespace dsr {
inline string public_key(Session& probe) {
    curl_certinfo* info=nullptr;
    curl_easy_getinfo(probe.handle.get(), CURLINFO_CERTINFO,&info);
    if(info && info->num_of_certs) for(auto p=info->certinfo[0];p;p=p->next) {
        if(string(p->data).find("Cert:")!=0) continue;
        std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(p->data+5,-1),BIO_free);
        if(!bio) break;
        std::unique_ptr<X509,decltype(&X509_free)> cert(PEM_read_bio_X509(bio.get(),nullptr,nullptr,nullptr),X509_free);
        if(!cert) break;
        unsigned char* raw=nullptr;
        int n=i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert.get()),&raw);
        if(n<=0) break;
        unsigned char hash[32],encoded[45];
        int ok=EVP_Digest(raw,n,hash,nullptr,EVP_sha256(),nullptr);
        OPENSSL_free(raw);
        if(ok && EVP_EncodeBlock(encoded,hash,32)==44)
            return "sha256//"+string(reinterpret_cast<char*>(encoded));
    }
    throw std::runtime_error("Cannot read the switch public key.");
}

inline string inspect_key(const string& host,string* model=nullptr) {
    // Unauthenticated probe only. Credentials are sent on a separate pinned handle.
    Session probe(host,"sha256//AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=");
    probe.set(CURLOPT_PINNEDPUBLICKEY, static_cast<const char*>(nullptr));
    probe.set(CURLOPT_CERTINFO,1L);
    auto html=probe.request("login");
    if(model){
        std::smatch m;
        if(!std::regex_search(html,m,std::regex("<title> *Avocent +(DSR[0-9]+) *</title>",std::regex::icase)))
            throw std::runtime_error("No Avocent DSR login page found.");
        *model=m[1].str();
    }
    return public_key(probe);
}

inline string prop(xmlNode* node,const char* key=nullptr) {
    std::unique_ptr<xmlChar,decltype(xmlFree)> x(key?xmlGetProp(node,BAD_CAST key):xmlNodeGetContent(node),xmlFree);
    return x?reinterpret_cast<char*>(x.get()):"";
}
struct Form {
    std::unique_ptr<xmlDoc,decltype(&xmlFreeDoc)> doc;
    explicit Form(const string& html): doc(htmlReadMemory(html.data(),html.size(),nullptr,nullptr,
        HTML_PARSE_NONET|HTML_PARSE_NOERROR|HTML_PARSE_NOWARNING),xmlFreeDoc) {
        if(!doc) throw std::runtime_error("Invalid response");
    }
    std::vector<xmlNode*> nodes(const string& query) const {
        std::unique_ptr<xmlXPathContext,decltype(&xmlXPathFreeContext)> ctx(xmlXPathNewContext(doc.get()),xmlXPathFreeContext);
        if(!ctx) throw std::bad_alloc();
        std::unique_ptr<xmlXPathObject,decltype(&xmlXPathFreeObject)> result(
            xmlXPathEvalExpression(BAD_CAST query.c_str(),ctx.get()),xmlXPathFreeObject);
        std::vector<xmlNode*> v;
        if(result && result->nodesetval) for(int i=0;i<result->nodesetval->nodeNr;++i)
            v.push_back(result->nodesetval->nodeTab[i]);
        return v;
    }
    string value(const string& name) const {
        auto v=nodes("//input[@name='"+name+"'] | //select[@name='"+name+"']/option[@selected]");
        if(v.empty()) return {};
        return prop(v.front(),"value");
    }
};
inline string settings(const string& html,bool vm) {
    Form f(html);
    if(f.value("saveParms")!=(vm?"settings-vm":"settings-kvm")) throw std::runtime_error("Settings unavailable");
    string out;
    if(vm) out="Session lock\t"+f.value("amp.vmSessionLock.value")+"\nDrive mapping\t"+f.value("amp.vmAccessMode.value")+"\n";
    else {
        out="Inactivity timeout\t"+(f.nodes("//input[@name='enableTimeout' and @checked]").empty()?string("Off"):f.value("timeoutDur")+" min")+
        "\nLogin timeout\t"+f.value("loginTimeoutDur")+" s\nVideo noise compensation\t"+f.value("amp.videoNoise.value")+"\n";
    }
    for(string key:{"KM","Video","VM"}) if(vm==(key=="VM")){
        string modes;
        int i=0;
        for(string mode:{"DES","3DES","128-bit SSL","AES"}) {
            auto state=f.value("amp."+key+"Encryption."+std::to_string(i++)+".enabled.value");
            if(state=="enabled") modes+=(modes.empty()?"":", ")+mode;
            else if(state!="disabled") throw std::runtime_error("Unknown encryption settings");
        }
        out+=(key=="KM"?string("Keyboard and mouse"):key)+" encryption\t"+(modes.empty()?"None selected":modes)+"\n";
    }
    return out;
}

struct Account {
    string name, role="1", level="4", oid, index;
    std::map<string,string> options;
    std::set<string> selected;
    bool operator==(const Account& b) const {
        return name==b.name && role==b.role && level==b.level && oid==b.oid &&
            index==b.index && options==b.options && selected==b.selected;
    }
};
template<class Session>
inline Account account(Session& s,const string& name) {
    Account a;
    a.name=name;
    Form list(s.read("view-local-accounts"));
    for(auto link:list.nodes("//a[contains(@href,'file=settings-account')]")) {
        auto spans=list.nodes("//span[starts-with(@id,'name')]");
        for(auto sp:spans) if(sp->parent==link && prop(sp)==name) {
            std::smatch match;
            string url=prop(link,"href");
            if(!std::regex_search(url,match,std::regex("&userindex=([0-9]+)$"))) continue;
            a.index=match[1].str();
            auto id=prop(sp,"id").substr(4);
            if(std::regex_match(id,std::regex("[0-9]+")) && !list.nodes("//input[@id='cb"+id+"']").empty()) a.oid=id;
        }
    }
    if(!name.empty() && a.index.empty()) throw std::runtime_error("Account unavailable. Refresh the list.");
    Form f(name.empty()?s.read("addlocaluser"):s.request("settings-account&userID="+s.id+"&userindex="+a.index));
    if(f.value("saveParms")!=(name.empty()?"addlocaluser":"settings-account") ||
       (!name.empty() && f.value("oldName")!=name)) throw std::runtime_error("Account form changed or permission denied");
    a.level=f.value("amp.preemptionLevel.value");
    a.role=f.value("amp.accessLevel.value");
    if(!std::regex_match(a.level,std::regex("[1-4]")) || !std::regex_match(a.role,std::regex("[1-3]")))
        throw std::runtime_error("Unrecognized access level");
    for(auto opt:f.nodes("//select[@name='selectedDevicesTo' or @name='selectedDevicesFrom']/option")) {
        auto val=prop(opt,"value");
        if(val.empty() || val.find(',')!=string::npos) throw std::runtime_error("Unsupported device ID");
        a.options[val]=prop(opt);
        if(prop(opt->parent,"name")=="selectedDevicesTo") a.selected.insert(val);
    }
    return a;
}
template<class Session>
inline string apply_account(Session& s,const Account& before,const Account& next,const string& password,bool remove) {
    if(!(before==account(s,before.name))) throw std::runtime_error("Account changed. Reload before saving.");
    bool create=before.name.empty();
    string list="view-local-accounts", page=create?"addlocaluser":list;
    string data="file="+list+"&userID="+s.id;
    if(create){
        string users=parse_rows(s.read(list),views.at("users"));
        std::istringstream lines(users);
        for(string line;std::getline(lines,line);){
            auto existing=line.substr(0,line.find('\t'));
            if(existing.size()==next.name.size() && std::equal(existing.begin(),existing.end(),next.name.begin(),
                [](unsigned char a,unsigned char b){return std::tolower(a)==std::tolower(b);}))
                throw std::runtime_error("An account with that name already exists.");
        }
    }
    if(remove){
        if(create || before.oid.empty()) throw std::runtime_error("Missing account selection");
        data+="&saveParms="+list+"&action=Delete&oids=%2C"+before.oid;
    } else {
        if(create) data+="&wizardNavigation=&wizardPage=user&saveParms=addlocaluser&amp.oldName.value="+s.encode(next.name)+
            "&amp.password.value="+s.encode(password)+"&wizardNavigation=&wizardPage=devices";
        else data+="&saveParms=settings-account&showAccessLevel=true&oldName="+s.encode(before.name)+
            "&newName="+s.encode(next.name)+"&password="+s.encode(password);
        string devices;
        if(next.role=="1") for(auto& id:next.selected) devices+=(devices.empty()?"":",")+id;
        data+="&confirm="+s.encode(password)+"&amp.preemptionLevel.value="+next.level+
            "&amp.accessLevel.value="+next.role+"&selectedDevices="+s.encode(devices);
    }
    s.request(page+"&userID="+s.id,data);
    string rows=parse_rows(s.read(list),views.at("users"));
    if(remove) {
        if(("\n"+rows).find("\n"+next.name+"\t")!=string::npos) throw std::runtime_error("Deletion unconfirmed. Refresh accounts.");
    } else {
        auto actual=account(s,next.name);
        if(actual.role!=next.role || actual.level!=next.level || (next.role=="1" && next.selected!=actual.selected))
            throw std::runtime_error("Account details do not match. Check the switch before retrying.");
    }
    return rows;
}
}
