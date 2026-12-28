#include "switch_title.hpp"
#include <iostream>
int main(){
    const char* cases[][2]={
      {"<title>Avocent DSR8030</title>","DSR8030"},
      {"<TITLE> 2162DS Explorer </TITLE>","2162DS"},
      {"<title>Dell 2162DS Login</title>","2162DS"},
      {"<title>2162DS</title>","2162DS"},
      {"<title>2161DS Explorer</title>",""},
      {"<title>Unknown</title>2162DS Explorer",""},
      {"<title>fake2162DS</title>",""},
      {"<title>2162DS",""},
      {"",""}};
    for(auto& c:cases) if(dsr::identify_title(c[0])!=c[1])return 1;
    std::string sample="<title>2162DS Explorer</title><form method='post' action='/login.php'></form>";
    if(!dsr::dell_login_page(sample+"</html>") || dsr::dell_login_page(sample)
       || dsr::dell_login_page("<title>2162DS Explorer</title></html>"))return 2;
    std::cout<<"12/12 OK\n";
}
