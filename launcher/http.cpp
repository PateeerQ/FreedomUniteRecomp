// FreedomUniteRecomp launcher -- see http.h.
#include "http.h"
#include "config.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>

static std::wstring W(const std::string &s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), (int)w.size());
    return w;
}

int http_send(const std::string &method, const std::string &url, const std::string &headers, const std::string &data,
              std::string &body, std::string &err) {
    body.clear();
    err.clear();
    std::wstring wurl = W(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = 2048;
    wchar_t extra[2048];
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { err = "bad URL"; return 0; }
    std::wstring object = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);

    const std::wstring agent = W("FreedomUniteRecomp-Launcher/" LAUNCHER_VERSION);
    HINTERNET s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { err = "WinHTTP is not available"; return 0; }
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
    HINTERNET c = WinHttpConnect(s, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, W(method).c_str(), object.c_str(), NULL, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                    : NULL;
    DWORD status = 0;
    const std::wstring h = W(headers);
    if (r && WinHttpSendRequest(r, h.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : h.c_str(), (DWORD)-1L,
                                data.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)data.data(), (DWORD)data.size(),
                                (DWORD)data.size(), 0) &&
        WinHttpReceiveResponse(r, NULL)) {
        DWORD len = sizeof status;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &len, WINHTTP_NO_HEADER_INDEX);
        for (;;) {
            DWORD avail = 0, got = 0;
            bool cut = !WinHttpQueryDataAvailable(r, &avail);
            if (!cut && !avail) break;
            std::string chunk(avail, '\0');
            cut = cut || !WinHttpReadData(r, chunk.data(), avail, &got);
            if (cut) {
                err = "the connection was lost (error " + std::to_string(GetLastError()) + ")";
                status = 0;
                break;
            }
            if (!got) break;
            body.append(chunk.data(), got);
        }
        DWORD all = 0;                      // an answer that was cut off ends without an error
        len = sizeof all;
        if (status && WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                          &all, &len, WINHTTP_NO_HEADER_INDEX) && body.size() < all) {
            err = "the connection was lost";
            status = 0;
        }
    } else {
        err = "no connection (error " + std::to_string(GetLastError()) + ")";
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return (int)status;
}

static bool request(const std::string &url, const std::string *form, std::string &body, std::string &err) {
    const int status = http_send(form ? "POST" : "GET", url,
                                 form ? "Accept: application/json, */*\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                                      : "Accept: application/json, */*\r\n",
                                 form ? *form : std::string(), body, err);
    if (status && status != 200) err = "HTTP " + std::to_string(status);
    return status == 200;
}

bool http_get(const std::string &url, std::string &body, std::string &err) { return request(url, nullptr, body, err); }
bool http_post(const std::string &url, const std::string &form, std::string &body, std::string &err) {
    return request(url, &form, body, err);
}

#else   // Linux and the Steam Deck: the system's libcurl, opened at run time (host/curl_dl.c)
#include "curl_dl.h"
#include <cstdlib>

static bool request(const std::string &url, const std::string *form, std::string &body, std::string &err) {
    body.clear();
    char *b = nullptr;
    size_t n = 0;
    char e[160];
    const int status = mhfu_curl_request(url.c_str(), form ? form->data() : nullptr, form ? form->size() : 0, nullptr,
                                         "application/json, */*", "FreedomUniteRecomp-Launcher/" LAUNCHER_VERSION, &b, &n,
                                         e, sizeof e);
    if (b) body.assign(b, n);
    std::free(b);
    if (status == 200) return true;
    err = status ? "HTTP " + std::to_string(status) : std::string(e[0] ? e : "no connection");
    return false;
}

bool http_get(const std::string &url, std::string &body, std::string &err) { return request(url, nullptr, body, err); }
bool http_post(const std::string &url, const std::string &form, std::string &body, std::string &err) {
    return request(url, &form, body, err);
}

#endif
