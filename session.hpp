#pragma once
#include <curl/curl.h>
#include "management.hpp"
#include "switch_title.hpp"
#include <iostream>
#include <map>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>


namespace dsr {
using std::string;
inline size_t collect(char* data, size_t size, size_t count, void* dest) {
    auto& body = *static_cast<string*>(dest);
    if (size && count > (4*1024*1024-body.size())/size) return 0;
    try { body.append(data, size*count); } catch (...) { return 0; }
    return size*count;
}

struct Session {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle{curl_easy_init(), curl_easy_cleanup};
    string base, logout, id;
    template<class T> void set(CURLoption key, T value) {
        if (curl_easy_setopt(handle.get(), key, value) != CURLE_OK)
            throw std::runtime_error("Unsupported curl option");
    }
    Session(const string& host, const string& pin) {
        if (!handle || !std::regex_match(host, std::regex("[A-Za-z0-9.-]+")) ||
            !std::regex_match(pin, std::regex("sha256//[A-Za-z0-9+/]{43}=")))
            throw std::runtime_error("Expected hostname and SHA256 public key pin");
        base = "https://" + host + "/cgi-bin/kvm.cgi?&file=";
        set(CURLOPT_PROXY, "");
        set(CURLOPT_PINNEDPUBLICKEY, pin.c_str());
        // Legacy device certificate. Require the explicitly supplied key instead.
        set(CURLOPT_SSL_VERIFYPEER, 0L);
        set(CURLOPT_SSL_VERIFYHOST, 0L);
        set(CURLOPT_COOKIEFILE, "");
        set(CURLOPT_TIMEOUT, 12L);
        set(CURLOPT_WRITEFUNCTION, collect);
    }
    string encode(const string& value) {
        std::unique_ptr<char, decltype(&curl_free)> p(
            curl_easy_escape(handle.get(), value.c_str(), value.size()), curl_free);
        if (!p) throw std::runtime_error("Form encoding failed");
        return p.get();
    }
    string request(const string& page, const string& form = {}) {
        string body;
#ifdef RELAY_PORTABLE_WEB
        auto ca=bundled_certs()/"ca-certificates.crt";
        if(std::filesystem::is_regular_file(ca))set(CURLOPT_CAINFO,ca.string().c_str());
#endif
        set(CURLOPT_URL, (base+page).c_str());
        set(CURLOPT_WRITEDATA, &body);
        if (form.empty()) set(CURLOPT_HTTPGET, 1L);
        else set(CURLOPT_COPYPOSTFIELDS, form.c_str());
        char diag[CURL_ERROR_SIZE]{};set(CURLOPT_ERRORBUFFER,diag);
        auto code = curl_easy_perform(handle.get());
        set(CURLOPT_ERRORBUFFER,static_cast<char*>(nullptr));
        // Some DSR firmware closes HTTP/1.0 without TLS close_notify.
        // Accept only the specific EOF after a complete close-delimited HTML response.
        if (code != CURLE_OK) {
            curl_off_t length=-1;
            curl_easy_getinfo(handle.get(),CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,&length);
            auto end=body.find_last_not_of(" \r\n\t");
            if(code!=CURLE_RECV_ERROR || string(diag)!="Unexpected TLS EOF (missing close_notify)" ||
               length!=-1 || end==string::npos || end<6 || (body.compare(end-6,7,"</html>")!=0 && body.compare(end-6,7,"</jnlp>")!=0))
                throw std::runtime_error(curl_easy_strerror(code));
        }
        long status = 0;
        curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
        if (status != 200) throw std::runtime_error("Unexpected HTTP response");
        return body;
    }
    #include "dell_session.inc"
    string dell_logout;
    void login(const string& user, const string& password) {
        if(dell){dell_login(user,password);return;}
        request("login");
        auto page = request("login", "action=SAVE&saveParms=login&filename=login"
            "&spcDevice=(NULL)&spcSocket=(NULL)&spcInlet=(NULL)&index=(NULL)"
            "&userindex=(NULL)&id=(NULL)&loginUsername="+encode(user)+
            "&loginPassword="+encode(password));
        std::smatch m;
        if (!std::regex_search(page,m,std::regex("view-units-by-target-devices&userid=([0-9]+)",std::regex::icase)))
            throw std::runtime_error("Login failed or unknown switch response");
        logout = "logout&userID="+m[1].str();
        id=m[1].str();
    }
    string read(const string& page) {
        return request(page+"&userID="+id);
    }
    string list(const string& user, const string& password, const View& view) {
        login(user,password);
        return read(view.page);
    }
    ~Session() {
        if(dell && !dell_logout.empty()){
            try{dell_page(dell_logout);}catch(...){std::cerr<<"Dell sign out failed\n";}
            return;
        }
        if (!logout.empty()) {
            try { request(logout); }
            catch (...) { std::cerr << "Switch logout failed\n"; }
        }
    }
};
}
