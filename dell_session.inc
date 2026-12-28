// Included inside Session. Every request stays on the selected HTTPS origin.
// Cookies are scoped to the in-memory curl handle; never persist credentials.
bool dell=false, dellHomeConfirmed=false;
string targetPath;
string dell_origin() const { return base.substr(0,base.find('/',8)); }
string local_path(string path) const {
    string origin=dell_origin();
    if(path.rfind(origin+"/",0)==0)path.erase(0,origin.size());
    if(path.empty() || path.size()>2048 || path.find_first_of("\r\n\\ \t#")!=string::npos ||
       path.find("..")!=string::npos || path.find(':')!=string::npos || path.rfind("//",0)==0)
        throw std::runtime_error("Refused unexpected Dell navigation.");
    if(path.front()!='/')path.insert(0,"/");
    return path;
}
struct Reply {
    string body,location;
    static size_t header(char* data,size_t size,size_t n,void* out) noexcept {
        try {
            string line(data,size*n);
            auto& self=*static_cast<Reply*>(out);
            if(line.rfind("HTTP/",0)==0)self.location.clear();
            if(line.size()>=9 && curl_strnequal(line.c_str(),"Location:",9)){
                auto i=line.find_first_not_of(" \t",9);
                if(i!=string::npos)self.location=line.substr(i,line.find_last_not_of(" \r\n\t")-i+1);
            }
            return size*n;
        } catch(...){return 0;}
    }
};
string dell_page(string path,const string& form={},string* finalPath=nullptr){
    path=local_path(path);
    for(int step=0;step<6;++step){
        string url=dell_origin()+path;
        Reply reply;
        char diag[CURL_ERROR_SIZE]{};
        set(CURLOPT_URL,url.c_str());
        set(CURLOPT_WRITEDATA,&reply.body);
        set(CURLOPT_HEADERFUNCTION,Reply::header);
        set(CURLOPT_HEADERDATA,&reply);
        set(CURLOPT_ERRORBUFFER,diag);
        if(step==0&&!form.empty())set(CURLOPT_COPYPOSTFIELDS,form.c_str());
        else set(CURLOPT_HTTPGET,1L);
        auto rc=curl_easy_perform(handle.get());
        set(CURLOPT_ERRORBUFFER,static_cast<char*>(nullptr));
        set(CURLOPT_WRITEDATA,static_cast<void*>(nullptr));
        set(CURLOPT_HEADERDATA,static_cast<void*>(nullptr));
        set(CURLOPT_HEADERFUNCTION,static_cast<curl_write_callback>(nullptr));
        set(CURLOPT_POSTFIELDS,static_cast<char*>(nullptr));
        set(CURLOPT_HTTPGET,1L);
        long http=0;curl_off_t length=-1;
        curl_easy_getinfo(handle.get(),CURLINFO_RESPONSE_CODE,&http);
        curl_easy_getinfo(handle.get(),CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,&length);
        bool redirect=http==302||http==303||http==301;
        auto& body=reply.body;
        auto last=body.find_last_not_of(" \t\r\n");
        bool complete=last!=string::npos && last>=6 &&
             (body.compare(last-6,7,"</html>")==0||body.compare(last-6,7,"</jnlp>")==0);
        bool closed=rc==CURLE_RECV_ERROR&&length==-1&&
             string(diag).find("missing close_notify")!=string::npos;
        if(rc!=CURLE_OK&&!(closed&&(complete||(redirect&&body.empty()&&!reply.location.empty()))))
            throw std::runtime_error("Dell HTTPS: "+string(curl_easy_strerror(rc))+" (HTTP "+std::to_string(http)+")");
        if(redirect){path=local_path(reply.location);continue;}
        if(http!=200)throw std::runtime_error("Dell HTTP "+std::to_string(http));
        if(finalPath)*finalPath=path;
        return std::move(reply.body);
    }
    throw std::runtime_error("Dell redirect limit reached.");
}
void dell_login(const string& user,const string& password){
    string path;
    auto html=dell_page("/login-banner.php",{},&path);
    if(path!="/login.php" || !dell_login_page(html))
        throw std::runtime_error("Unexpected login page or banner. Open the web UI first.");
    auto data="action=login&token=&loginUsername="+encode(user)+"&loginPassword="+encode(password);
    auto home=dell_page("/login.php",data,&targetPath);
    if(dell_login_page(home)||home.find("name=\"loginPassword\"")!=string::npos)
        throw std::runtime_error("Dell login did not complete. Check the web interface before retrying.");
    dellHomeConfirmed=targetPath=="/home.php";
    if(!dellHomeConfirmed)throw std::runtime_error("Unexpected post-login page. Check the web UI.");
    dell_home=std::move(home);
}
string dell_home;
