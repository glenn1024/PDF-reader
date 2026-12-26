#include <winsock2.h>
#include <ws2tcpip.h>
#include "drive.h"
#include "net.h"
#include "pdf.h"
#include "resource.h"
#include <bcrypt.h>
#include <commctrl.h>
#include <shellapi.h>
#include <wincrypt.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

#ifdef DRIVE_TEST_BASE  // 只供自動測試使用:改連本機的模擬伺服器
#define AUTH_URL DRIVE_TEST_BASE "/auth"
#define TOKEN_URL DRIVE_TEST_BASE "/token"
#define FILES_URL DRIVE_TEST_BASE "/files"
#define UPLOAD_URL DRIVE_TEST_BASE "/upload"
#else
#define AUTH_URL "https://accounts.google.com/o/oauth2/v2/auth"
#define TOKEN_URL "https://oauth2.googleapis.com/token"
#define FILES_URL "https://www.googleapis.com/drive/v3/files"
#define UPLOAD_URL "https://www.googleapis.com/upload/drive/v3/files"
#endif

namespace {

// ---- 小工具 ----

std::string urlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || strchr("-_.~", c) != nullptr)
            o += (char)c;
        else
            (o += '%') += {hex[c >> 4], hex[c & 15]};
    }
    return o;
}

std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            o += s[i] == '+' ? ' ' : s[i];
        }
    }
    return o;
}

std::string base64url(const unsigned char* d, size_t n) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string o;
    unsigned v = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        v = v << 8 | d[i];
        for (bits += 8; bits >= 6; bits -= 6) o += t[v >> (bits - 6) & 63];
    }
    if (bits) o += t[v << (6 - bits) & 63];
    return o;
}

std::string randomToken() {
    unsigned char b[32];
    if (BCryptGenRandom(nullptr, b, sizeof b, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) abort();
    return base64url(b, sizeof b);
}

std::string sha256url(const std::string& s) {
    Hash h(BCRYPT_SHA256_ALGORITHM);
    h.add(s.data(), (DWORD)s.size());
    std::vector<unsigned char> d = h.digest();
    return base64url(d.data(), d.size());
}

// ---- 設定:以 DPAPI 加密後存在登錄檔 ----

const wchar_t* kKey = L"Software\\PDFReader";
const wchar_t* kToken = L"RefreshTokenRW";  // 可讀寫權限的權杖;舊版唯讀權杖不沿用

void saveSecret(const wchar_t* name, const std::string& value) {
    if (value.empty()) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, name);
        return;
    }
    DATA_BLOB in{(DWORD)value.size(), (BYTE*)value.data()}, out{};
    if (!CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return;
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, name, REG_BINARY, out.pbData, out.cbData);
    LocalFree(out.pbData);
}

std::string loadSecret(const wchar_t* name) {
    DWORD n = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_BINARY, nullptr, nullptr, &n) || !n) return {};
    std::vector<BYTE> b(n);
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, name, RRF_RT_REG_BINARY, nullptr, b.data(), &n)) return {};
    DATA_BLOB in{n, b.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string s((char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    return s;
}

int postToken(const std::string& form, const Cancel& cancel, Json& out) {
    Request q;
    q.url = TOKEN_URL;
    q.method = L"POST";
    q.type = L"application/x-www-form-urlencoded";
    q.body = form;
    return httpJson(q, cancel, out);
}


// ---- 登入 ----

struct Session {
    std::string clientId, clientSecret, access;
};
Session g_session;  // 只在 UI 執行緒讀寫;背景工作使用複本

std::string queryParam(const std::string& q, const std::string& key) {
    size_t i = 0;
    while (i < q.size()) {
        size_t e = q.find('&', i);
        if (e == std::string::npos) e = q.size();
        if (q.compare(i, key.size() + 1, key + "=") == 0) return urlDecode(q.substr(i + key.size() + 1, e - i - key.size() - 1));
        i = e + 1;
    }
    return {};
}

bool readable(SOCKET s, int ms) {
    fd_set f;
    FD_ZERO(&f);
    FD_SET(s, &f);
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return select(0, &f, nullptr, nullptr, &tv) == 1;
}

// 在 127.0.0.1 等瀏覽器帶著授權碼導回來
std::string waitForCode(SOCKET ls, const std::string& state, const Cancel& cancel) {
    ULONGLONG end = GetTickCount64() + 5 * 60 * 1000;
    while (!*cancel && GetTickCount64() < end) {
        if (!readable(ls, 200)) continue;
        SOCKET c = accept(ls, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        std::string req;
        char buf[4096];
        while (req.size() < 16384 && req.find("\r\n") == std::string::npos && readable(c, 2000)) {
            int n = recv(c, buf, sizeof buf, 0);
            if (n <= 0) break;
            req.append(buf, n);
        }
        std::string code;
        bool ours = false;
        size_t q = req.find("/?"), sp = req.find(' ', 4);
        if (req.compare(0, 6, "GET /?") == 0 && q != std::string::npos && sp != std::string::npos) {
            std::string query = req.substr(q + 2, sp - q - 2);
            ours = queryParam(query, "state") == state;  // 防止偽造的導回請求
            if (ours) code = queryParam(query, "code");
        }
        std::string html = std::string("<!doctype html><meta charset=utf-8><title>PDF Reader</title>"
                                       "<body style='font:18px sans-serif;text-align:center;margin-top:20vh'>") +
                           (code.empty() ? "登入未完成。" : "登入完成,可以關閉此分頁並回到 PDF Reader。");
        std::string resp = "HTTP/1.1 " + std::string(ours ? "200 OK" : "404 Not Found") +
                           "\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                           std::to_string(html.size()) + "\r\n\r\n" + html;
        send(c, resp.data(), (int)resp.size(), 0);
        shutdown(c, SD_SEND);
        closesocket(c);
        if (ours) return code;
    }
    return {};
}

bool login(Session& s, const Cancel& cancel) {
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = sizeof a;
    if (bind(ls, (sockaddr*)&a, sizeof a) || listen(ls, 4) || getsockname(ls, (sockaddr*)&a, &alen)) {
        closesocket(ls);
        return false;
    }
    std::string redirect = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port));
    std::string verifier = randomToken(), state = randomToken();
    std::string url = AUTH_URL "?response_type=code&access_type=offline&prompt=consent&code_challenge_method=S256"
                      "&scope=https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fdrive"
                      "&client_id=" + urlEncode(s.clientId) + "&redirect_uri=" + urlEncode(redirect) +
                      "&code_challenge=" + sha256url(verifier) + "&state=" + state;
    ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    std::string code = waitForCode(ls, state, cancel);
    closesocket(ls);
    if (code.empty()) return false;
    std::string form = "grant_type=authorization_code&code=" + urlEncode(code) + "&client_id=" + urlEncode(s.clientId) +
                       "&client_secret=" + urlEncode(s.clientSecret) + "&redirect_uri=" + urlEncode(redirect) +
                       "&code_verifier=" + verifier;
    Json j;
    if (postToken(form, cancel, j) != 200) return false;
    s.access = j["access_token"].str;
    if (!j["refresh_token"].str.empty()) saveSecret(kToken, j["refresh_token"].str);
    return !s.access.empty();
}

enum class Auth { Ok, Offline, Failed };

Auth authorize(Session& s, const Cancel& cancel) {
    std::string refresh = loadSecret(kToken);
    if (!refresh.empty()) {
        std::string form = "grant_type=refresh_token&refresh_token=" + urlEncode(refresh) + "&client_id=" +
                           urlEncode(s.clientId) + "&client_secret=" + urlEncode(s.clientSecret);
        Json j;
        int st = postToken(form, cancel, j);
        s.access = j["access_token"].str;
        if (!s.access.empty()) return Auth::Ok;
        if (st != 400 && st != 401) return Auth::Offline;  // 網路問題不必重新登入
        saveSecret(kToken, "");
    }
    return login(s, cancel) ? Auth::Ok : Auth::Failed;
}

// 執行帶權杖的請求;權杖過期時更新後重試一次
int authed(Session& s, const Cancel& cancel, std::wstring& error, const std::function<int(const std::string&)>& call) {
    int st = 401;
    for (int attempt = 0; attempt < 2 && st == 401; attempt++) {
        if (s.access.empty()) {
            Auth a = authorize(s, cancel);
            if (a != Auth::Ok) {
                error = a == Auth::Offline ? L"無法連線到 Google,請檢查網路。" : L"登入未完成,或用戶端 ID/密鑰不正確。\n\n若要重新設定,請按住 Shift 再點「Google 雲端」。";
                return 0;
            }
        }
        st = call(s.access);
        if (st == 401) s.access.clear();
    }
    if (st == 403) error = L"Google 拒絕存取,請確認專案已啟用 Google Drive API,且登入時已允許存取雲端硬碟。";
    else if (st != 200) error = L"無法存取 Google 雲端硬碟(" + std::to_wstring(st) + L")。";
    return st;
}

// ---- 背景工作 ----

struct Item { std::string id; std::wstring name, modified; };

struct Result {
    unsigned seq = 0;
    bool ok = false, conflict = false;
    Session session;
    std::wstring error, tempPath;
    std::string md5;
    std::vector<Item> items;
};

enum class Task { List, Download, Upload };

constexpr UINT WM_RESULT = WM_APP + 1, WM_PROGRESS = WM_APP + 2;

struct Job {
    HWND dlg;
    Cancel cancel;
    unsigned seq;
    Task task;
    Session session;
    std::string arg;  // 搜尋字串或檔案 ID
    std::wstring path = {};  // 以下僅供上傳使用
    std::string md5 = {};
    bool force = false;
};

std::wstring localTime(const std::string& iso) {  // 2026-01-02T03:04:05.000Z
    SYSTEMTIME u{}, l{};
    if (iso.size() < 16) return {};
    u.wYear = (WORD)atoi(iso.c_str());
    u.wMonth = (WORD)atoi(iso.c_str() + 5);
    u.wDay = (WORD)atoi(iso.c_str() + 8);
    u.wHour = (WORD)atoi(iso.c_str() + 11);
    u.wMinute = (WORD)atoi(iso.c_str() + 14);
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &u, &l)) l = u;
    wchar_t b[32];
    wsprintfW(b, L"%04d/%02d/%02d %02d:%02d", l.wYear, l.wMonth, l.wDay, l.wHour, l.wMinute);
    return b;
}

void runList(Job& job, Result& r) {
    std::string q = "mimeType='application/pdf' and trashed=false";
    if (!job.arg.empty()) {
        q += " and name contains '";
        for (char c : job.arg) {
            if (c == '\'' || c == '\\') q += '\\';
            q += c;
        }
        q += "'";
    }
    std::string url = FILES_URL "?pageSize=100&orderBy=modifiedTime%20desc&fields=files(id%2Cname%2CmodifiedTime)"
                      "&supportsAllDrives=true&includeItemsFromAllDrives=true&q=" + urlEncode(q);
    Json j;
    r.ok = authed(r.session, job.cancel, r.error, [&](const std::string& t) { return httpJson(get(url, t), job.cancel, j); }) == 200;
    for (auto& f : j["files"].arr) r.items.push_back({f["id"].str, widen(f["name"].str), localTime(f["modifiedTime"].str)});
}

void runDownload(Job& job, Result& r) {
    std::string url = FILES_URL "/" + urlEncode(job.arg) + "?alt=media&supportsAllDrives=true";
    std::wstring path = tempPdfPath();
    int st = authed(r.session, job.cancel, r.error, [&](const std::string& t) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (f == INVALID_HANDLE_VALUE) return 0;
        ULONGLONG total = 0;
        Hash md5(BCRYPT_MD5_ALGORITHM);
        int s = http(get(url, t), job.cancel, [&](const char* d, DWORD n) {
            DWORD w = 0;
            md5.add(d, n);
            total += n;
            PostMessageW(job.dlg, WM_PROGRESS, (WPARAM)(total / 1024), job.seq);
            return WriteFile(f, d, n, &w, nullptr) && w == n;
        });
        CloseHandle(f);
        r.md5 = md5.hex();
        return s;
    });
    r.ok = st == 200;
    if (r.ok) r.tempPath = path;
    else DeleteFileW(path.c_str());
}

void runUpload(Job& job, Result& r) {
    std::string id = urlEncode(job.arg);
    // 1. 確認可以編輯,且雲端內容仍是當初下載的版本
    Json meta;
    std::string metaUrl = FILES_URL "/" + id + "?supportsAllDrives=true&fields=md5Checksum%2Ctrashed%2Ccapabilities%2FcanEdit";
    int st = authed(r.session, job.cancel, r.error, [&](const std::string& t) { return httpJson(get(metaUrl, t), job.cancel, meta); });
    if (st == 404 || (st == 200 && meta["trashed"].str == "true")) r.error = L"雲端上的檔案已被刪除或移到垃圾桶。";
    if (st != 200 || meta["trashed"].str == "true") return;
    if (meta["capabilities"]["canEdit"].str != "true") {
        r.error = L"你對這個雲端檔案只有檢視權限,無法存回。";
        return;
    }
    if (!job.force && meta["md5Checksum"].str != job.md5) {
        r.conflict = true;
        return;
    }
    // 2. 建立可續傳的上傳工作;全部傳完之前,雲端上的檔案不會變動
    HANDLE f = CreateFileW(job.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        r.error = L"無法讀取暫存檔。";
        return;
    }
    std::string location;
    st = authed(r.session, job.cancel, r.error, [&](const std::string& t) {
        Request q = get(UPLOAD_URL "/" + id + "?uploadType=resumable&supportsAllDrives=true&fields=md5Checksum", t);
        q.method = L"PATCH";
        q.type = L"application/json; charset=UTF-8";
        q.body = "{}";
        q.location = &location;
        Json ignored;
        return httpJson(q, job.cancel, ignored);
    });
    // 3. 傳送內容
    if (st == 200) {
        Request q;
        q.url = location;
        q.method = L"PUT";
        q.type = L"application/pdf";
        q.file = f;
        q.fileSize = GetFileSize(f, nullptr);
        q.sent = [&](DWORD n) { PostMessageW(job.dlg, WM_PROGRESS, (WPARAM)(n / 1024), job.seq); };
        Json done;
        st = location.empty() ? 0 : httpJson(q, job.cancel, done);
        r.ok = st == 200;
        r.md5 = done["md5Checksum"].str;
        if (!r.ok) r.error = L"上傳中斷(" + std::to_wstring(st) + L"),請檢查網路後再試。";
    }
    CloseHandle(f);
}

DWORD WINAPI worker(void* p) {
    std::unique_ptr<Job> job((Job*)p);
    auto* r = new Result;
    r->seq = job->seq;
    r->session = job->session;
    if (job->task == Task::List) runList(*job, *r);
    else if (job->task == Task::Download) runDownload(*job, *r);
    else runUpload(*job, *r);
    if (*job->cancel || !PostMessageW(job->dlg, WM_RESULT, 0, (LPARAM)r)) {  // 視窗已關閉
        if (!r->tempPath.empty()) DeleteFileW(r->tempPath.c_str());
        delete r;
    }
    return 0;
}

void launch(Job* job) {
    HANDLE t = CreateThread(nullptr, 0, worker, job, 0, nullptr);
    if (t) CloseHandle(t);
    else delete job;
}

bool needLogin() { return g_session.access.empty() && loadSecret(kToken).empty(); }

// ---- 視窗 ----

INT_PTR CALLBACK setupProc(HWND d, UINT m, WPARAM w, LPARAM) {
    if (m == WM_INITDIALOG) {
        SetDlgItemTextW(d, IDC_ID, widen(g_session.clientId).c_str());
        SetFocus(GetDlgItem(d, IDC_ID));
        return FALSE;
    }
    if (m != WM_COMMAND) return FALSE;
    if (LOWORD(w) == IDC_HELPLINK)
        ShellExecuteW(d, L"open", L"https://console.cloud.google.com/apis/credentials", nullptr, nullptr, SW_SHOWNORMAL);
    if (LOWORD(w) == IDCANCEL) EndDialog(d, 0);
    if (LOWORD(w) == IDOK) {
        auto get = [&](int id) {
            wchar_t b[512];
            GetDlgItemTextW(d, id, b, 512);
            std::string s = narrow(b);
            size_t a = s.find_first_not_of(" \t\r\n"), z = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, z - a + 1);
        };
        std::string id = get(IDC_ID), secret = get(IDC_SECRET);
        if (id.empty() || secret.empty()) {
            MessageBoxW(d, L"請填入用戶端 ID 與密鑰。", L"PDF Reader", MB_ICONINFORMATION);
            return TRUE;
        }
        g_session = {id, secret, ""};
        saveSecret(L"ClientId", id);
        saveSecret(L"ClientSecret", secret);
        saveSecret(kToken, "");
        EndDialog(d, 1);
    }
    return TRUE;
}

struct Picker {
    DriveFile* out;
    Cancel cancel;
    unsigned seq = 0;
    bool downloading = false;
    std::vector<Item> items;

    void status(HWND d, const std::wstring& s) { SetDlgItemTextW(d, IDC_STATUS, s.c_str()); }

    void start(HWND d, bool download, const std::string& arg) {
        if (cancel) *cancel = true;
        cancel = std::make_shared<std::atomic<bool>>(false);
        downloading = download;
        EnableWindow(GetDlgItem(d, IDOK), FALSE);
        launch(new Job{d, cancel, ++seq, download ? Task::Download : Task::List, g_session, arg});
    }

    void list(HWND d) {
        wchar_t b[256];
        GetDlgItemTextW(d, IDC_SEARCH, b, 256);
        status(d, needLogin() ? L"請在瀏覽器中完成登入…" : L"讀取中…");
        if (needLogin()) EnableWindow(GetDlgItem(d, IDC_SEARCH), FALSE);  // 避免等待登入時重複開啟瀏覽器
        start(d, false, narrow(b));
    }

    int selected(HWND d) { return (int)SendDlgItemMessageW(d, IDC_LIST, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED); }

    void openSelected(HWND d) {
        int i = selected(d);
        if (downloading || i < 0 || i >= (int)items.size()) return;
        KillTimer(d, 1);
        out->name = items[i].name;
        out->id = items[i].id;
        status(d, L"下載中…");
        EnableWindow(GetDlgItem(d, IDC_LIST), FALSE);
        EnableWindow(GetDlgItem(d, IDC_SEARCH), FALSE);
        start(d, true, items[i].id);
    }

    void finish(HWND d, Result& r) {
        if (r.seq != seq) {
            if (!r.tempPath.empty()) DeleteFileW(r.tempPath.c_str());
            return;
        }
        g_session = r.session;
        if (downloading && r.ok) {
            out->tempPath = r.tempPath;
            out->md5 = r.md5;
            EndDialog(d, 1);
            return;
        }
        HWND search = GetDlgItem(d, IDC_SEARCH);
        if (!IsWindowEnabled(search)) {
            EnableWindow(search, TRUE);
            SetFocus(search);
        }
        if (downloading) {
            downloading = false;
            EnableWindow(GetDlgItem(d, IDC_LIST), TRUE);
            EnableWindow(GetDlgItem(d, IDOK), selected(d) >= 0);
        } else {
            HWND lv = GetDlgItem(d, IDC_LIST);
            ListView_DeleteAllItems(lv);
            items = std::move(r.items);
            for (int i = 0; i < (int)items.size(); i++) {
                LVITEMW it{};
                it.mask = LVIF_TEXT;
                it.iItem = i;
                it.pszText = &items[i].name[0];
                SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
                it.iSubItem = 1;
                it.pszText = &items[i].modified[0];
                SendMessageW(lv, LVM_SETITEMTEXTW, i, (LPARAM)&it);
            }
        }
        status(d, !r.ok ? r.error
                  : items.empty() ? L"找不到 PDF 檔案。"
                  : items.size() >= 100 ? L"顯示最近修改的 100 個,可搜尋檔名找更多。"
                                        : std::to_wstring(items.size()) + L" 個 PDF 檔案");
        if (!r.ok) MessageBoxW(d, r.error.c_str(), L"Google 雲端硬碟", MB_ICONWARNING);
    }
};

INT_PTR CALLBACK pickerProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* p = (Picker*)GetWindowLongPtrW(d, DWLP_USER);
    switch (m) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(d, DWLP_USER, l);
        p = (Picker*)l;
        HWND lv = GetDlgItem(d, IDC_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        RECT rc;
        GetClientRect(lv, &rc);
        int dateW = MulDiv(130, GetDpiForWindow(d), 96);
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (wchar_t*)L"名稱";
        c.cx = rc.right - dateW - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(d));
        SendMessageW(lv, LVM_INSERTCOLUMNW, 0, (LPARAM)&c);
        c.pszText = (wchar_t*)L"修改時間";
        c.cx = dateW;
        SendMessageW(lv, LVM_INSERTCOLUMNW, 1, (LPARAM)&c);
        p->list(d);
        return TRUE;
    }
    case WM_RESULT: {
        std::unique_ptr<Result> r((Result*)l);
        p->finish(d, *r);
        return TRUE;
    }
    case WM_PROGRESS:
        if ((unsigned)l == p->seq) {
            wchar_t b[64];
            wsprintfW(b, L"下載中… %u.%u MB", (unsigned)(w / 1024), (unsigned)(w % 1024 * 10 / 1024));
            p->status(d, b);
        }
        return TRUE;
    case WM_TIMER:
        KillTimer(d, 1);
        p->list(d);
        return TRUE;
    case WM_NOTIFY: {
        auto* n = (NMHDR*)l;
        if (n->idFrom != IDC_LIST) break;
        if (n->code == LVN_ITEMCHANGED && !p->downloading) EnableWindow(GetDlgItem(d, IDOK), p->selected(d) >= 0);
        if (n->code == NM_DBLCLK) p->openSelected(d);
        break;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDC_SEARCH && HIWORD(w) == EN_CHANGE) SetTimer(d, 1, 400, nullptr);  // 停止輸入後再搜尋
        if (LOWORD(w) == IDOK) p->openSelected(d);
        if (LOWORD(w) == IDC_LOGOUT) {
            saveSecret(kToken, "");
            g_session.access.clear();
            EndDialog(d, 0);
        }
        if (LOWORD(w) == IDCANCEL) EndDialog(d, 0);
        return TRUE;
    case WM_DESTROY:
        *p->cancel = true;
        break;
    }
    return FALSE;
}

struct Uploader {  // path 為空時改為下載
    DriveFile* file;
    std::wstring path;
    Cancel cancel = std::make_shared<std::atomic<bool>>(false);
    unsigned totalKB = 0;

    void start(HWND d, bool force) {
        SetDlgItemTextW(d, IDC_STATUS, needLogin() ? L"請在瀏覽器中完成登入…" : path.empty() ? L"正在從 Google 雲端硬碟下載…" : L"正在存回 Google 雲端硬碟…");
        if (path.empty()) {
            launch(new Job{d, cancel, 1, Task::Download, g_session, file->id});
            return;
        }
        launch(new Job{d, cancel, 1, Task::Upload, g_session, file->id, path, file->md5, force});
    }
};

INT_PTR CALLBACK uploadProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* p = (Uploader*)GetWindowLongPtrW(d, DWLP_USER);
    switch (m) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(d, DWLP_USER, l);
        p = (Uploader*)l;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        GetFileAttributesExW(p->path.c_str(), GetFileExInfoStandard, &a);
        p->totalKB = a.nFileSizeLow / 1024;
        p->start(d, false);
        return TRUE;
    }
    case WM_PROGRESS: {
        wchar_t b[64];
        if (p->path.empty()) {
            wsprintfW(b, L"下載中… %u.%u MB", (unsigned)(w / 1024), (unsigned)(w % 1024 * 10 / 1024));
            SetDlgItemTextW(d, IDC_STATUS, b);
            return TRUE;
        }
        unsigned pct = p->totalKB ? (unsigned)((ULONGLONG)w * 100 / p->totalKB) : 100;
        wsprintfW(b, L"正在存回 Google 雲端硬碟… %u%%", std::min(pct, 100u));
        SetDlgItemTextW(d, IDC_STATUS, b);
        return TRUE;
    }
    case WM_RESULT: {
        std::unique_ptr<Result> r((Result*)l);
        g_session = r->session;
        if (p->path.empty()) {
            if (r->ok) {
                p->file->tempPath = r->tempPath;
                p->file->md5 = r->md5;
            } else {
                MessageBoxW(d, r->error.c_str(), L"Google 雲端硬碟", MB_ICONWARNING);
            }
            EndDialog(d, r->ok);
            return TRUE;
        }
        if (r->conflict) {
            if (MessageBoxW(d, L"這個檔案在你開啟之後,雲端上的版本已被修改。\n\n要用目前的版本覆寫嗎?選「否」可改用 Ctrl+Shift+S 存在電腦。",
                            L"Google 雲端硬碟", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES)
                p->start(d, true);
            else
                EndDialog(d, 0);
            return TRUE;
        }
        if (r->ok) p->file->md5 = r->md5;
        else MessageBoxW(d, (r->error + L"\n\n標記仍保留在畫面上,可再按一次儲存,或用 Ctrl+Shift+S 存在電腦。").c_str(),
                         L"尚未存回雲端", MB_ICONWARNING);
        EndDialog(d, r->ok);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) EndDialog(d, 0);
        return TRUE;
    case WM_DESTROY:
        *p->cancel = true;
        break;
    }
    return FALSE;
}

}  // namespace

bool uploadDriveFile(HWND owner, DriveFile& file, const std::wstring& path) {
    Uploader u{&file, path};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_UPLOAD), owner, uploadProc, (LPARAM)&u) == 1;
}

bool driveLoggedIn() { return !loadSecret(kToken).empty(); }

std::wstring driveDesktopFolder() {
    DWORD drives = GetLogicalDrives();
    for (int i = 2; i < 26; i++) {  // 串流模式:虛擬磁碟機
        if (!(drives >> i & 1)) continue;
        wchar_t root[] = {(wchar_t)(L'A' + i), L':', L'\\', 0}, label[64] = L"";
        UINT type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;  // 略過可能卡住的網路磁碟
        if (GetVolumeInformationW(root, label, 64, nullptr, nullptr, nullptr, nullptr, 0) && !lstrcmpiW(label, L"Google Drive"))
            return root;
    }
    wchar_t home[MAX_PATH];  // 鏡像模式:使用者資料夾內的實體資料夾
    if (DWORD n = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH); n && n < MAX_PATH)
        for (const wchar_t* name : {L"我的雲端硬碟", L"My Drive", L"我的云端硬盘"}) {
            std::wstring p = std::wstring(home) + L"\\" + name;
            DWORD a = GetFileAttributesW(p.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return p;
        }
    return {};
}

static bool prepare(HWND owner, bool setup) {  // 載入 OAuth 用戶端;沒有時請使用者設定
    static bool wsa = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    if (!wsa) return false;
    if (g_session.clientId.empty()) {
        g_session.clientId = loadSecret(L"ClientId");
        g_session.clientSecret = loadSecret(L"ClientSecret");
    }
    return !(setup || g_session.clientId.empty() || g_session.clientSecret.empty()) ||
           DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SETUP), owner, setupProc, 0) == 1;
}

bool downloadDriveFile(HWND owner, DriveFile& file) {
    return prepare(owner, false) && uploadDriveFile(owner, file, L"");
}

bool pickDriveFile(HWND owner, DriveFile& out) {
    if (!prepare(owner, GetKeyState(VK_SHIFT) < 0)) return false;
    Picker p{&out};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_DRIVE), owner, pickerProc, (LPARAM)&p) == 1;
}
