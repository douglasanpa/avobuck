#pragma once
#include <regex>
#include <string>
namespace dsr {
inline std::string identify_title(const std::string& html) {
    static const std::regex tag(R"(<title\s*>\s*([^<]{1,120})</title\s*>)",std::regex::icase);
    static const std::regex dsr_model(R"(Avocent\s+(DSR[0-9]+)\s*)",std::regex::icase);
    static const std::regex dell(R"((Dell\s+)?2162DS(\s+(Explorer|Login))?\s*)",std::regex::icase);
    std::smatch m;
    if (!std::regex_search(html,m,tag)) return {};
    const auto title=m[1].str();
    if (std::regex_match(title,m,dsr_model)) return m[1].str();
    if (std::regex_match(title,dell)) return "2162DS";
    return {};
}
inline bool dell_login_page(const std::string& html) {
    auto end = html.find_last_not_of(" \r\n\t");
    return end != std::string::npos && end >= 6 &&
        html.compare(end - 6, 7, "</html>") == 0 &&
        identify_title(html) == "2162DS" &&
        (html.find("action='/login.php'") != std::string::npos ||
         html.find("action=\"/login.php\"") != std::string::npos);
}
}
