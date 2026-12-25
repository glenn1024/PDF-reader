#include "net.h"
#include <winhttp.h>
#include <algorithm>
#include <cctype>
#include <cstring>

std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

Hash::Hash(const wchar_t* algorithm) {
    if (BCryptOpenAlgorithmProvider(&alg_, algorithm, nullptr, 0) == 0) BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0);
}
Hash::~Hash() {
    if (hash_) BCryptDestroyHash(hash_);
    if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
}
std::vector<unsigned char> Hash::digest() {
    DWORD len = 0, n = 0;
    if (!hash_ || BCryptGetProperty(hash_, BCRYPT_HASH_LENGTH, (PUCHAR)&len, sizeof len, &n, 0) != 0) return {};
    std::vector<unsigned char> d(len);
    if (BCryptFinishHash(hash_, d.data(), len, 0) != 0) d.clear();
    return d;
}
std::string Hash::hex() {
    std::string o;
    for (unsigned char c : digest()) (o += "0123456789abcdef"[c >> 4]) += "0123456789abcdef"[c & 15];
    return o;
}

namespace {

class JsonParser {
public:
    explicit JsonParser(const std::string& s) : p_(s.c_str()) {}
    Json parse(int depth = 0) {
        Json j;
        skip();
        if (depth > 32) return j;
        if (*p_ == '{') {
            for (p_++; skip(), *p_ == '"';) {
                std::string k = string();
                skip();
                if (*p_ != ':') break;
                p_++;
                j.obj.emplace_back(std::move(k), parse(depth + 1));
                if (!comma()) break;
            }
            if (*p_ == '}') p_++;
        } else if (*p_ == '[') {
            for (p_++; skip(), *p_ && *p_ != ']';) {
                j.arr.push_back(parse(depth + 1));
                if (!comma()) break;
            }
            if (*p_ == ']') p_++;
        } else if (*p_ == '"') {
            j.str = string();
        } else {
            while (*p_ && !strchr(",]} \r\n\t", *p_)) j.str += *p_++;
        }
        return j;
    }

private:
    const char* p_;
    void skip() { while (*p_ && strchr(" \r\n\t", *p_)) p_++; }
    bool comma() { skip(); return *p_ == ',' ? (p_++, true) : false; }
    unsigned hex4() {
        unsigned v = 0;
        for (int i = 0; i < 4 && isxdigit((unsigned char)*p_); i++, p_++)
            v = v * 16 + (*p_ <= '9' ? *p_ - '0' : (*p_ | 32) - 'a' + 10);
        return v;
    }
    std::string string() {
        std::string o;
        for (p_++; *p_ && *p_ != '"';) {
            if (*p_ != '\\') { o += *p_++; continue; }
            char c = *++p_;
            if (!c) break;
            p_++;
            if (c == 'u') {
                std::wstring w(1, (wchar_t)hex4());
                if (w[0] >= 0xD800 && w[0] < 0xDC00 && p_[0] == '\\' && p_[1] == 'u') { p_ += 2; w += (wchar_t)hex4(); }
                o += narrow(w);
            } else {
                o += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
            }
        }
        if (*p_) p_++;
        return o;
    }
};

struct HInternet {
    HINTERNET h;
    ~HInternet() { if (h) WinHttpCloseHandle(h); }
    operator HINTERNET() const { return h; }
};

}  // namespace

Request get(const std::string& url, const std::string& bearer) {
    Request q;
    q.url = url;
    q.bearer = bearer;
    return q;
}

int http(const Request& q, const Cancel& cancel, const Sink& sink) {
    std::wstring u = widen(q.url);
    URL_COMPONENTS c{sizeof c};
    c.dwHostNameLength = c.dwUrlPathLength = c.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(u.c_str(), 0, 0, &c)) return 0;
    HInternet s{WinHttpOpen(L"PDFReader/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    if (!s) return 0;
    bool upload = q.file != INVALID_HANDLE_VALUE;
    WinHttpSetTimeouts(s, 15000, 15000, upload ? 120000 : 30000, upload ? 120000 : 30000);
    HInternet con{WinHttpConnect(s, std::wstring(c.lpszHostName, c.dwHostNameLength).c_str(), c.nPort, 0)};
    if (!con) return 0;
    HInternet r{WinHttpOpenRequest(con, q.method, c.lpszUrlPath, nullptr, nullptr, nullptr,
                                   c.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)};
    if (!r) return 0;
    std::wstring h;
    if (!q.bearer.empty()) h += L"Authorization: Bearer " + widen(q.bearer) + L"\r\n";
    if (q.type) h += std::wstring(L"Content-Type: ") + q.type + L"\r\n";
    DWORD len = (DWORD)q.body.size();
    if (!WinHttpSendRequest(r, h.empty() ? nullptr : h.c_str(), h.empty() ? 0 : (DWORD)-1,
                            len ? (void*)q.body.data() : nullptr, len, upload ? q.fileSize : len, 0))
        return 0;
    std::vector<char> buf(64 * 1024);
    for (DWORD total = 0; upload && total < q.fileSize;) {
        DWORD got = 0, put = 0;
        if (*cancel || !ReadFile(q.file, buf.data(), std::min((DWORD)buf.size(), q.fileSize - total), &got, nullptr) || !got ||
            !WinHttpWriteData(r, buf.data(), got, &put) || put != got)
            return 0;
        total += got;
        if (q.sent) q.sent(total);
    }
    if (!WinHttpReceiveResponse(r, nullptr)) return 0;
    DWORD status = 0, n = sizeof status;
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &n, nullptr);
    if (status != 200) return (int)status;
    if (q.location) {
        wchar_t loc[4096];
        n = sizeof loc;
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_LOCATION, nullptr, loc, &n, nullptr)) *q.location = narrow(loc);
    }
    for (;;) {
        DWORD got = 0;
        if (*cancel || !WinHttpReadData(r, buf.data(), (DWORD)buf.size(), &got)) return 0;
        if (!got) return 200;
        if (!sink(buf.data(), got)) return 0;
    }
}

int httpJson(const Request& q, const Cancel& cancel, Json& out) {
    std::string body;
    int st = http(q, cancel, [&](const char* d, DWORD n) { body.append(d, n); return body.size() < (16u << 20); });
    if (st == 200) out = JsonParser(body).parse();
    return st;
}

