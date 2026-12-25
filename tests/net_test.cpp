// 連線測試:用程式本身的網路程式碼查詢真正的 GitHub Releases,下載安裝檔並核對 SHA-256。
#include <cstdio>
#include "net.h"

int main() {
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    Json r;
    int st = httpJson(get("https://api.github.com/repos/glenn1024/PDF-reader/releases/latest"), cancel, r);
    printf("latest: HTTP %d %s\n", st, r["tag_name"].str.c_str());
    if (st == 403 || st == 404 || st == 429) {
        printf("skipped (rate limited or no release)\n");
        return 0;
    }
    if (st != 200) return 1;
    for (auto& a : r["assets"].arr) {
        if (a["name"].str.find("PDFReader-Setup-") != 0) continue;
        Hash sha(BCRYPT_SHA256_ALGORITHM);
        unsigned long long n = 0;
        st = http(get(a["browser_download_url"].str), cancel, [&](const char* d, DWORD len) { sha.add(d, len); n += len; return true; });
        bool ok = st == 200 && "sha256:" + sha.hex() == a["digest"].str;
        printf("%s: HTTP %d, %llu bytes, digest %s\n", a["name"].str.c_str(), st, n, ok ? "ok" : "MISMATCH");
        return ok ? 0 : 1;
    }
    printf("no installer in the latest release\n");
    return 1;
}
