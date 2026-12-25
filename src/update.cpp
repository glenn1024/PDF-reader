#include "update.h"
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include "net.h"
#include "resource.h"

#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif
#define RELEASES_PAGE L"https://github.com/glenn1024/PDF-reader/releases/latest"
#ifdef UPDATE_TEST_BASE  // 只供自動測試使用:改連本機的模擬伺服器
#define LATEST_URL UPDATE_TEST_BASE "/latest"
#define DOWNLOAD_PREFIX UPDATE_TEST_BASE "/"
#else
#define LATEST_URL "https://api.github.com/repos/glenn1024/PDF-reader/releases/latest"
#define DOWNLOAD_PREFIX "https://github.com/glenn1024/PDF-reader/releases/download/"
#endif

namespace {

constexpr UINT WM_RESULT = WM_APP + 1, WM_PROGRESS = WM_APP + 2;
constexpr DWORD kMaxSize = 200u << 20;

struct Release {
    int status = 0;
    std::string version, url, sha256;
    unsigned long long size = 0;
    bool newer = false;
};

struct Job {
    HWND dlg;
    Cancel cancel;
    bool download;
    Release release;
    std::wstring path;
    bool ok;
};

bool parseVersion(const std::string& s, int (&v)[3]) {
    int n = 0;
    return sscanf(s.c_str(), "%d.%d.%d%n", &v[0], &v[1], &v[2], &n) == 3 && n == (int)s.size();
}

void check(Job& j) {
    Json r;
    j.release.status = httpJson(get(LATEST_URL), j.cancel, r);
    std::string tag = r["tag_name"].str;
    int latest[3], mine[3];
    if (j.release.status != 200 || tag.empty() || tag[0] != 'v' || !parseVersion(tag.substr(1), latest) || !parseVersion(APP_VERSION, mine))
        return;
    j.release.version = tag.substr(1);
    j.release.newer = std::lexicographical_compare(mine, mine + 3, latest, latest + 3);
    for (auto& a : r["assets"].arr) {
        if (a["name"].str != "PDFReader-Setup-" + j.release.version + ".exe") continue;
        std::string digest = a["digest"].str, url = a["browser_download_url"].str;
        if (digest.compare(0, 7, "sha256:") || digest.size() != 71 || url.compare(0, strlen(DOWNLOAD_PREFIX), DOWNLOAD_PREFIX)) continue;
        j.release.url = url;
        j.release.sha256 = digest.substr(7);
        j.release.size = strtoull(a["size"].str.c_str(), nullptr, 10);
    }
    j.ok = true;
}

void download(Job& j) {
    HANDLE f = CreateFileW(j.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    Hash sha(BCRYPT_SHA256_ALGORITHM);
    DWORD total = 0;
    int st = http(get(j.release.url), j.cancel, [&](const char* d, DWORD n) {
        DWORD w = 0;
        if ((total += n) > kMaxSize) return false;
        sha.add(d, n);
        PostMessageW(j.dlg, WM_PROGRESS, j.release.size ? (WPARAM)std::min(100ull, total * 100ull / j.release.size) : 0, 0);
        return WriteFile(f, d, n, &w, nullptr) && w == n;
    });
    CloseHandle(f);
    j.ok = st == 200 && sha.hex() == j.release.sha256;
    if (!j.ok) DeleteFileW(j.path.c_str());
}

DWORD WINAPI worker(void* p) {
    auto* j = (Job*)p;
    j->download ? download(*j) : check(*j);
    if (*j->cancel || !PostMessageW(j->dlg, WM_RESULT, 0, (LPARAM)j)) {  // 視窗已關閉
        if (j->download) DeleteFileW(j->path.c_str());
        delete j;
    }
    return 0;
}

std::wstring exeDir() {
    wchar_t b[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, b, MAX_PATH * 4);
    std::wstring s(b, n);
    return s.substr(0, s.find_last_of(L'\\'));
}

bool installed() {  // 免安裝版沒有對應的安裝紀錄
    wchar_t b[MAX_PATH * 4];
    DWORD n = sizeof b;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PDFReader", L"InstallLocation",
                        RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS && !lstrcmpiW(b, exeDir().c_str());
}

std::wstring setupPath() {
    wchar_t dir[MAX_PATH + 1];
    GetTempPathW(MAX_PATH + 1, dir);
    return std::wstring(dir) + L"PDFReader-Update.exe";
}

struct State {
    std::wstring setup;
    Cancel cancel = std::make_shared<std::atomic<bool>>(false);

    void start(HWND d, bool download, const Release& r) {
        SetDlgItemTextW(d, IDC_STATUS, download ? L"正在下載更新…" : L"正在檢查更新…");
        auto* j = new Job{d, cancel, download, r, setup, false};
        HANDLE t = CreateThread(nullptr, 0, worker, j, 0, nullptr);
        if (t) CloseHandle(t);
        else delete j;
    }

    // 回傳 true 表示結束視窗
    bool checked(HWND d, const Job& j) {
        const Release& r = j.release;
        if (!j.ok) {
            MessageBoxW(d, r.status == 404 ? L"找不到更新資訊。可能尚未發佈任何版本,或發佈頁面目前不是公開的。"
                           : r.status == 403 || r.status == 429 ? L"GitHub 暫時限制查詢次數,請稍後再試。"
                                                                : L"無法檢查更新,請確認網路連線後再試。",
                        L"檢查更新", MB_ICONWARNING);
            return true;
        }
        std::wstring mine = widen(APP_VERSION), latest = widen(r.version);
        if (!r.newer) {
            MessageBoxW(d, (L"目前已是最新版本(" + mine + L")。").c_str(), L"檢查更新", MB_ICONINFORMATION);
            return true;
        }
        std::wstring text = L"有新版本 " + latest + L"(目前是 " + mine + L")。\n\n";
        if (!installed() || r.url.empty()) {
            text += installed() ? L"這個版本需要手動下載。要開啟下載頁面嗎?" : L"你使用的是免安裝版,需要手動下載。要開啟下載頁面嗎?";
            if (MessageBoxW(d, text.c_str(), L"檢查更新", MB_YESNO | MB_ICONINFORMATION) == IDYES)
                ShellExecuteW(d, L"open", RELEASES_PAGE, nullptr, nullptr, SW_SHOWNORMAL);
            return true;
        }
        text += L"要立即更新嗎?程式會自動關閉、安裝並重新開啟。";
        if (MessageBoxW(d, text.c_str(), L"檢查更新", MB_YESNO | MB_ICONQUESTION) != IDYES) return true;
        start(d, true, r);
        return false;
    }
};

INT_PTR CALLBACK proc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* s = (State*)GetWindowLongPtrW(d, DWLP_USER);
    switch (m) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(d, DWLP_USER, l);
        ((State*)l)->start(d, false, {});
        return TRUE;
    case WM_PROGRESS: {
        wchar_t b[64];
        wsprintfW(b, L"正在下載更新… %u%%", (unsigned)w);
        SetDlgItemTextW(d, IDC_STATUS, b);
        return TRUE;
    }
    case WM_RESULT: {
        std::unique_ptr<Job> j((Job*)l);
        if (!j->download) {
            if (s->checked(d, *j)) EndDialog(d, 0);
            return TRUE;
        }
        if (!j->ok) MessageBoxW(d, L"下載失敗,或檔案核對不符,已取消更新。請稍後再試。", L"檢查更新", MB_ICONWARNING);
        EndDialog(d, j->ok);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) EndDialog(d, 0);
        return TRUE;
    case WM_DESTROY:
        *s->cancel = true;
        break;
    }
    return FALSE;
}

}  // namespace

void cleanUpdateFiles() { DeleteFileW(setupPath().c_str()); }

bool downloadUpdate(HWND owner, std::wstring& setup) {
    State s;
    setup = s.setup = setupPath();
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_UPLOAD), owner, proc, (LPARAM)&s) == 1;
}
