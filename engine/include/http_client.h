// http_client.h - minimal blocking JSON-over-HTTP client (libcurl).
#pragma once

#include <string>

namespace are {

struct HttpResponse {
    long code = -1;      // HTTP status, -1 on transport error
    std::string body;
    bool ok() const { return code >= 200 && code < 300; }
};

class HttpClient {
public:
    explicit HttpClient(std::string base_url, long timeout_ms = 5000);
    ~HttpClient();
    HttpResponse get(const std::string& path) const;
    HttpResponse post(const std::string& path, const std::string& json_body) const;
    const std::string& base() const { return base_; }

private:
    HttpResponse request(const std::string& path, const std::string* body) const;
    std::string base_;
    long timeout_ms_;
};

}  // namespace are
