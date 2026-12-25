// 共用的網路工具:UTF-8 轉換、雜湊、JSON、HTTPS。
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& w);

class Hash {
public:
    explicit Hash(const wchar_t* algorithm);  // BCRYPT_*_ALGORITHM
    ~Hash();
    Hash(const Hash&) = delete;
    Hash& operator=(const Hash&) = delete;
    void add(const char* d, DWORD n) { if (hash_) BCryptHashData(hash_, (PUCHAR)d, n, 0); }
    std::vector<unsigned char> digest();  // 失敗時為空
    std::string hex();

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

// 最小 JSON:只需物件、陣列、字串,其餘值以原文保存
struct Json {
    std::string str;
    std::vector<std::pair<std::string, Json>> obj;
    std::vector<Json> arr;
    const Json& operator[](const char* k) const {
        static const Json none;
        for (auto& p : obj)
            if (p.first == k) return p.second;
        return none;
    }
};

using Cancel = std::shared_ptr<std::atomic<bool>>;
using Sink = std::function<bool(const char*, DWORD)>;

struct Request {
    std::string url, bearer;
    const wchar_t* method = L"GET";
    const wchar_t* type = nullptr;          // Content-Type
    std::string body;
    HANDLE file = INVALID_HANDLE_VALUE;     // 有效時以檔案內容作為本文
    DWORD fileSize = 0;
    std::function<void(DWORD)> sent;        // 已上傳的位元組數
    std::string* location = nullptr;        // 接收 Location 標頭
};

Request get(const std::string& url, const std::string& bearer = {});

// 回傳 HTTP 狀態碼;連線失敗或傳輸中斷回傳 0。只有 200 的內容才交給 sink。
int http(const Request& q, const Cancel& cancel, const Sink& sink);
int httpJson(const Request& q, const Cancel& cancel, Json& out);
