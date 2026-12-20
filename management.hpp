#pragma once
#include <libxml/HTMLparser.h>
#include <libxml/xpath.h>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace dsr {
using std::string;
struct View {
    string page;
    size_t skip, columns;
};
inline const std::map<string, View> views{
    {"targets", {"view-units-by-target-devices",0,3}},
    {"users", {"view-local-accounts",1,3}},
    {"sessions", {"view-sessions",1,4}},
    {"modules", {"view-iq-adaptors",1,6}},
    {"versions", {"view-versions",0,2}},
    {"roles", {"addlocaluser",0,1}}
};

inline string parse_rows(const string& page, const View& view) {
    std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
        htmlReadMemory(page.data(), page.size(), nullptr, nullptr,
            HTML_PARSE_NONET|HTML_PARSE_NOERROR|HTML_PARSE_NOWARNING),xmlFreeDoc);
    if (!doc) throw std::runtime_error("Invalid HTML");
    std::unique_ptr<xmlXPathContext, decltype(&xmlXPathFreeContext)> context(
        xmlXPathNewContext(doc.get()),xmlXPathFreeContext);
    if (!context) throw std::bad_alloc();
    const bool roles = view.page=="addlocaluser";
    const char* query = roles ? "//select[@name='amp.accessLevel.value']/option"
        : "//tr[td[starts-with(@class,'list-item-')]]";
    std::unique_ptr<xmlXPathObject, decltype(&xmlXPathFreeObject)> result(
        xmlXPathEvalExpression(BAD_CAST query,context.get()),xmlXPathFreeObject);
    if (!result || !result->nodesetval) throw std::runtime_error("Invalid result");
    if (!result->nodesetval->nodeNr) {
        if (view.page=="view-sessions" && page.find("name=\"saveParms\" value=\"view-sessions\"")!=string::npos)
            return {};
        throw std::runtime_error("No recognizable rows");
    }
    string output;
    for (int i=0; i<result->nodesetval->nodeNr; ++i) {
        auto row=result->nodesetval->nodeTab[i];
        std::vector<string> fields;
        for (auto node=roles ? row : row->children; node; node=roles ? nullptr : node->next) {
            if (!roles && !xmlStrEqual(node->name,BAD_CAST "td")) continue;
            std::unique_ptr<xmlChar, decltype(xmlFree)> raw(xmlNodeGetContent(node),xmlFree);
            if (!raw) throw std::bad_alloc();
            string field(reinterpret_cast<char*>(raw.get()));
            for (char& ch:field) if (static_cast<unsigned char>(ch)<32 || ch==127) ch=' ';
            for (size_t pos=0; (pos=field.find("\xc2\xa0",pos))!=string::npos;)
                field.replace(pos,2," ");
            field.erase(0,field.find_first_not_of(" "));
            field.erase(field.find_last_not_of(" ")+1);
            fields.push_back(field);
        }
        if (fields.size()<view.skip+view.columns)
            throw std::runtime_error("Unexpected switch table layout");
        for (size_t j=0;j<view.columns;++j) {
            if (j) output+='\t';
            output+=fields[view.skip+j];
        }
        output+='\n';
    }
    return output;
}
}
