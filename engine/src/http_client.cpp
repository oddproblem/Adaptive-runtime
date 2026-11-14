// http_client.cpp
#include "http_client.h"

#include <curl/curl.h>

#include <mutex>

namespace are {

namespace {
size_t onData(char* ptr, size_t size, size_t n, void* user) {
    static_cast<std::string*>(user)->append(ptr, size * n);
    return size * n;
}
std::once_flag g_curl_once;
}  // namespace

HttpClient::HttpClient(std::string base_url, long timeout_ms)
    : base_(std::move(base_url)), timeout_ms_(timeout_ms) {
    std::call_once(g_curl_once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

HttpClient::~HttpClient() = default;

HttpResponse HttpClient::get(const std::string& path) const { return request(path, nullptr); }

HttpResponse HttpClient::post(const std::string& path, const std::string& body) const {
    return request(path, &body);
}

HttpResponse HttpClient::request(const std::string& path, const std::string* body) const {
    HttpResponse r;
    CURL* c = curl_easy_init();
    if (!c) return r;
    std::string url = base_ + path;
    struct curl_slist* hdr = nullptr;
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &r.body);
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, timeout_ms_);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    if (body) {
        hdr = curl_slist_append(hdr, "Content-Type: application/json");
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body->c_str());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, static_cast<long>(body->size()));
    }
    if (curl_easy_perform(c) == CURLE_OK)
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.code);
    if (hdr) curl_slist_free_all(hdr);
    curl_easy_cleanup(c);
    return r;
}

}  // namespace are
