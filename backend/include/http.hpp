#pragma once

#include <map>
#include <string>

namespace script::http {

struct Response {
    bool ok = false;
    int status = 0;
    std::string message;
    std::map<std::string, std::string> headers;
    std::string body;
};

Response request(const std::string& method, const std::string& url, const std::map<std::string, std::string>& headers, const std::string& body);

}
