// PDF Reader:主視窗、工具列、頁面檢視與滑鼠/鍵盤操作。
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
using std::max;
using std::min;
#include <gdiplus.h>
#include <cmath>
#include <list>
#include "drive.h"
#include "net.h"
#include "pdf.h"
#include "resource.h"
#include "update.h"
#include <uxtheme.h>

static const wchar_t* kTitle = L"PDF Reader";
constexpr int kTile = 1024;                       // 每塊點陣圖的邊長(像素)
constexpr size_t kTileBudget = 96u * 1024 * 1024;  // 點陣圖快取上限
constexpr double kMinZoom = 0.1, kMaxZoom = 6.0;

struct Color { const wchar_t* name; COLORREF rgb; };
static const Color kColors[] = {{L"黃色", RGB(255, 226, 74)}, {L"綠色", RGB(156, 226, 122)}, {L"藍色", RGB(140, 200, 255)},
                                {L"粉紅色", RGB(255, 160, 190)}, {L"紫色", RGB(208, 170, 250)}};
constexpr int kColorCount = 5;

enum Cmd {
    ID_OPEN = 1, ID_DRIVE, ID_SAVE, ID_SAVEAS, ID_ZOOMOUT, ID_ZOOMTEXT, ID_ZOOMIN, ID_FIT, ID_PAGE, ID_HIGHLIGHT,
    ID_COPY, ID_UNDO, ID_REDO, ID_REMOVE, ID_ESCAPE, ID_SIDEBAR, ID_BOOKMARK, ID_UPDATE, ID_RECENT,
    ID_COLOR = 100
};

struct Tile {
    int page, tx, ty, w, h;
    bool stale;
    HBITMAP bmp;
    void* bits;
};

struct Button {
    int id;
    std::wstring text;
    int width;  // 以 96 DPI 為準
    RECT rc;
};

// 一個分頁的狀態。目前的分頁放在 g 本身,其餘的存放在 g.tabs。
struct Tab {
    std::unique_ptr<PdfDoc> doc;
    std::wstring path, name;  // path 為空表示檔案來自雲端,儲存時上傳回 drive
    DriveFile drive;
    double zoom = 1;
    bool fit = true;
    int sx = 0, sy = 0;
    TextPos anchor, caret;
    struct { int page; double fy, fx; } pos{};  // 離開分頁時的位置
    std::vector<bool> expanded;                 // 離開分頁時目錄的展開狀態
    bool marksOpen = true, outlineOpen = true;
};

struct Recent {
    std::wstring path, name;  // 雲端檔案的 path 為空
    std::string driveId;
};

static struct App : Tab {
    HINSTANCE inst;
    HWND main, view, tree;
    HFONT font = nullptr, bold = nullptr;
    int dpi = 96;

    std::vector<Tab> tabs;  // 依顯示順序;tabs[active] 是空位,內容在 g
    int active = 0;
    int tabScroll = 0, tabHover = -1, tabPressed = -1;
    bool closeHover = false, closePressed = false;
    HWND tip = nullptr;
    std::vector<std::wstring> incoming;  // 其他程序傳來、等待開啟的檔案

    std::vector<Recent> recent;  // 最近開啟的在最前面
    int recentHover = -1, recentPressed = -1;  // kResumeRow 為起始畫面的勾選框
    bool resume = false;     // 啟動時繼續上次的內容
    bool restoring = false;  // 還原期間不更動「最近」的順序

    int contentW = 0, contentH = 0;
    std::vector<int> top;
    std::list<Tile> tiles;  // 最近使用的在最前面

    bool hlMode = false;
    int color = 0;
    enum { None, Text, Area } drag = None;
    int areaPage = 0;
    POINT areaFrom{}, areaTo{};  // 頁面內的裝置座標
    int menuPage = -1, menuAnnot = -1;

    std::vector<Button> buttons;
    int hover = 0, pressed = 0;

    bool sidebar = false, resizing = false;
    int sideWidth = 240;  // 以 96 DPI 為準
    HTREEITEM treeMarks = nullptr, treeRoot = nullptr;
    std::vector<HTREEITEM> treeItems;  // 與 outline() 的索引對應
    HTREEITEM treeCurrent = nullptr;   // 目前讀到的章節
    int pinned = -1, pinnedY = 0;      // 剛從目錄點選的項目;捲動後失效
} g;

static int S(int v) { return MulDiv(v, g.dpi, 96); }
static int toolbarH() { return S(44); }
static int tabsH() { return g.tabs.size() > 1 ? S(34) : 0; }  // 只有一份檔案時不佔空間
static int headerH() { return toolbarH() + tabsH(); }
static int splitterW() { return S(5); }
static int sidebarW() {  // 含分隔線;未顯示時為 0
    if (!g.sidebar || !g.doc) return 0;
    RECT r;
    GetClientRect(g.main, &r);
    return max(S(120), min(S(g.sideWidth), (int)r.right / 2)) + splitterW();
}

// ---- 版面 ----

static double scale() { return g.zoom * g.dpi / 72.0; }
static int pageW(int i) { return max(1, (int)std::lround(g.doc->pageSize(i).width * scale())); }
static int pageH(int i) { return max(1, (int)std::lround(g.doc->pageSize(i).height * scale())); }
static SIZE viewSize() {
    RECT r;
    GetClientRect(g.view, &r);
    return {r.right, r.bottom};
}
static POINT pageOrigin(int i) { return {(g.contentW - pageW(i)) / 2 - g.sx, g.top[i] - g.sy}; }

static int pageAtY(int y) {  // y 為內容座標
    int i = (int)(std::upper_bound(g.top.begin(), g.top.end(), y) - g.top.begin()) - 1;
    return max(0, i);
}
static int currentPage() { return g.doc ? pageAtY(g.sy + viewSize().cy / 3) : 0; }

static void dropTiles() {
    for (auto& t : g.tiles) DeleteObject(t.bmp);
    g.tiles.clear();
}

static void refreshToolbar() {
    RECT r;
    GetClientRect(g.main, &r);
    r.bottom = headerH();
    InvalidateRect(g.main, &r, FALSE);
}

static void updateTitle() {
    std::wstring t = g.doc ? (g.doc->dirty() ? L"● " : L"") + g.name + L" - " + kTitle : kTitle;
    SetWindowTextW(g.main, t.c_str());
    refreshToolbar();
}

static void markCurrentChapter();

static void applyScroll() {
    SIZE v = viewSize();
    g.sx = max(0, min(g.sx, g.contentW - (int)v.cx));
    g.sy = max(0, min(g.sy, g.contentH - (int)v.cy));
    SCROLLINFO si{sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS};
    si.nMax = g.doc ? g.contentH - 1 : 0;
    si.nPage = v.cy;
    si.nPos = g.sy;
    SetScrollInfo(g.view, SB_VERT, &si, TRUE);
    si.nMax = g.doc ? g.contentW - 1 : 0;
    si.nPage = v.cx;
    si.nPos = g.sx;
    SetScrollInfo(g.view, SB_HORZ, &si, TRUE);
    InvalidateRect(g.view, nullptr, FALSE);
    refreshToolbar();
    markCurrentChapter();
}

static void layout() {
    if (!g.doc) {
        g.contentW = g.contentH = g.sx = g.sy = 0;
        applyScroll();
        return;
    }
    int n = g.doc->pageCount(), gap = S(12), widest = 0, y = gap;
    g.top.resize(n);
    for (int i = 0; i < n; i++) {
        g.top[i] = y;
        y += pageH(i) + gap;
        widest = max(widest, pageW(i));
    }
    g.contentH = y;
    g.contentW = max((int)viewSize().cx, widest + 2 * gap);
    applyScroll();
}

static double fitZoom() {
    float w = 1;
    for (int i = 0; i < g.doc->pageCount(); i++) w = max(w, g.doc->pageSize(i).width);
    // 固定扣除捲軸寬度,避免捲軸出現與否造成來回縮放
    RECT r;
    GetClientRect(g.main, &r);
    int avail = r.right - sidebarW() - 2 * S(12) - GetSystemMetricsForDpi(SM_CXVSCROLL, g.dpi);
    return max(kMinZoom, min(kMaxZoom, avail * 72.0 / g.dpi / w));
}

// 縮放時讓 anchor(檢視區座標)下方的內容保持不動
static void setZoom(double z, bool fit, POINT anchor) {
    if (!g.doc) return;
    z = max(kMinZoom, min(kMaxZoom, z));
    int p = pageAtY(g.sy + anchor.y);
    POINT o = pageOrigin(p);
    double fx = double(anchor.x - o.x) / pageW(p), fy = double(anchor.y - o.y) / pageH(p);
    g.fit = fit;
    g.zoom = z;
    dropTiles();
    layout();
    g.sx = (g.contentW - pageW(p)) / 2 + (int)std::lround(fx * pageW(p)) - anchor.x;
    g.sy = g.top[p] + (int)std::lround(fy * pageH(p)) - anchor.y;
    applyScroll();
}
static POINT viewCenter() {
    SIZE v = viewSize();
    return {v.cx / 2, v.cy / 2};
}
static void zoomStep(int dir, POINT at) {
    static const double steps[] = {.1, .25, .33, .5, .67, .75, .9, 1, 1.1, 1.25, 1.5, 1.75, 2, 2.5, 3, 4, 5, 6};
    double z = g.zoom;
    if (dir > 0) {
        for (double s : steps)
            if (s > g.zoom + .005) { z = s; break; }
    } else {
        for (double s : steps)
            if (s < g.zoom - .005) z = s;
    }
    setZoom(z, false, at);
}

static void scrollBy(int dx, int dy) {
    g.sx += dx;
    g.sy += dy;
    applyScroll();
}
static void goToPage(int p) {
    if (!g.doc) return;
    g.sy = g.top[max(0, min(p, g.doc->pageCount() - 1))] - S(12);
    applyScroll();
}

static void turnPage(int dir) {
    if (!g.doc) return;
    int p = pageAtY(g.sy + S(12));
    if (g.sy != g.top[p] - S(12)) p = currentPage();  // 沒有對齊頁首時,以工具列顯示的頁碼為準
    if (dir > 0) {
        if (p + 1 < g.doc->pageCount()) goToPage(p + 1);
        return;
    }
    // 頁面很小時,檔尾附近的幾頁無法捲到最上面,要略過才會真的往前移動
    do p--;
    while (p > 0 && g.top[p] - S(12) >= g.sy);
    goToPage(p);
}

// ---- 頁面座標轉換 ----

static void toPage(int p, POINT dev, double& x, double& y) {
    FPDF_DeviceToPage(g.doc->page(p), 0, 0, pageW(p), pageH(p), 0, dev.x, dev.y, &x, &y);
}
static RECT toView(int p, const FS_RECTF& r) {
    int x1, y1, x2, y2;
    FPDF_PageToDevice(g.doc->page(p), 0, 0, pageW(p), pageH(p), 0, r.left, r.top, &x1, &y1);
    FPDF_PageToDevice(g.doc->page(p), 0, 0, pageW(p), pageH(p), 0, r.right, r.bottom, &x2, &y2);
    POINT o = pageOrigin(p);
    return {min(x1, x2) + o.x, min(y1, y2) + o.y, max(x1, x2) + o.x, max(y1, y2) + o.y};
}
// 檢視區座標 -> 頁碼與頁內裝置座標
static int locate(POINT pt, POINT& dev, bool clamp) {
    int p = pageAtY(g.sy + pt.y);
    POINT o = pageOrigin(p);
    dev = {pt.x - o.x, pt.y - o.y};
    if (clamp) {
        dev.x = max(0L, min(dev.x, (LONG)pageW(p) - 1));
        dev.y = max(0L, min(dev.y, (LONG)pageH(p) - 1));
    } else if (dev.x < 0 || dev.y < 0 || dev.x >= pageW(p) || dev.y >= pageH(p)) {
        return -1;
    }
    return p;
}
static TextPos textAt(POINT pt) {
    POINT dev;
    int p = locate(pt, dev, true);
    double x, y;
    toPage(p, dev, x, y);
    return g.doc->nearest(p, x, y);
}

static void goToItem(const OutlineItem& it) {
    if (it.page < 0) return;
    if (std::isnan(it.y)) {
        goToPage(it.page);
        return;
    }
    FPDF_PAGE p = g.doc->page(it.page);
    int x = 0, y = 0;
    FPDF_PageToDevice(p, 0, 0, pageW(it.page), pageH(it.page), 0, std::isnan(it.x) ? 0 : it.x, it.y, &x, &y);
    g.sy = g.top[it.page] + max(0, min(y, pageH(it.page))) - S(12);
    applyScroll();
}

// ---- 繪製 ----

static void renderTile(Tile& t) {
    FPDF_BITMAP b = FPDFBitmap_CreateEx(t.w, t.h, FPDFBitmap_BGRx, t.bits, t.w * 4);
    FPDFBitmap_FillRect(b, 0, 0, t.w, t.h, 0xFFFFFFFF);
    if (FPDF_PAGE p = g.doc->page(t.page))
        FPDF_RenderPageBitmap(b, p, -t.tx * kTile, -t.ty * kTile, pageW(t.page), pageH(t.page), 0, FPDF_ANNOT | FPDF_LCD_TEXT);
    FPDFBitmap_Destroy(b);
    t.stale = false;
}

static Tile* findTile(int page, int tx, int ty) {
    for (auto it = g.tiles.begin(); it != g.tiles.end(); ++it)
        if (it->page == page && it->tx == tx && it->ty == ty) {
            g.tiles.splice(g.tiles.begin(), g.tiles, it);
            return &g.tiles.front();
        }
    return nullptr;
}

static Tile* newTile(int page, int tx, int ty) {
    Tile t{page, tx, ty, min(kTile, pageW(page) - tx * kTile), min(kTile, pageH(page) - ty * kTile), true, nullptr, nullptr};
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), t.w, -t.h, 1, 32, BI_RGB};
    t.bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &t.bits, nullptr, 0);
    if (!t.bmp) return nullptr;
    g.tiles.push_front(t);
    return &g.tiles.front();
}

static void trimTiles(size_t visible) {
    size_t used = 0, n = 0;
    for (auto it = g.tiles.begin(); it != g.tiles.end();) {
        used += (size_t)it->w * it->h * 4;
        if (++n > visible && used > kTileBudget) {
            DeleteObject(it->bmp);
            it = g.tiles.erase(it);
        } else {
            ++it;
        }
    }
}

static void tint(HDC dc, const RECT& r, COLORREF c, BYTE alpha) {
    static HDC src = nullptr;
    static DWORD* px;
    if (!src) {
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), 1, 1, 1, 32, BI_RGB};
        src = CreateCompatibleDC(nullptr);
        SelectObject(src, CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0));
    }
    GdiFlush();
    *px = GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c);
    AlphaBlend(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, src, 0, 0, 1, 1, {AC_SRC_OVER, 0, alpha, 0});
}

static bool hasSelection() { return g.doc && g.anchor.page >= 0 && !(g.anchor == g.caret); }
static void selection(TextPos& a, TextPos& b) {
    a = min(g.anchor, g.caret);
    b = max(g.anchor, g.caret);
}
static std::vector<FS_RECTF> selectionRects(int page, TextPos a, TextPos b) {
    return g.doc->lineRects(page, page == a.page ? a.idx : 0, page == b.page ? b.idx : (int)g.doc->chars(page).size());
}
static RECT areaRect() {
    return {min(g.areaFrom.x, g.areaTo.x), min(g.areaFrom.y, g.areaTo.y), max(g.areaFrom.x, g.areaTo.x), max(g.areaFrom.y, g.areaTo.y)};
}

static void fill(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

// ---- 起始畫面:最近開啟的檔案 ----

static std::wstring recentPlace(const Recent& r) {  // 所在資料夾
    if (r.path.empty()) return L"Google 雲端硬碟";
    size_t i = r.path.find_last_of(L'\\');
    return i == std::wstring::npos ? L"" : r.path.substr(0, i <= 2 ? i + 1 : i);
}

constexpr int kResumeRow = 1000;

static int recentRows() {  // 起始畫面放得下的列數
    return max(0, min(min(8, (int)g.recent.size()), ((int)viewSize().cy - S(160)) / S(46)));
}
static RECT recentRect(int i) {
    SIZE v = viewSize();
    int n = recentRows(), w = max(S(100), min(S(560), (int)v.cx - S(40)));
    int x = ((int)v.cx - w) / 2, y = max(S(100), ((int)v.cy - n * S(46)) / 2) + i * S(46);
    return {x, y, x + w, y + S(46)};
}
static RECT resumeRect() {
    SIZE v = viewSize();
    int n = recentRows(), w = S(230), x = ((int)v.cx - w) / 2, y = n ? recentRect(n - 1).bottom + S(14) : (int)v.cy / 2 + S(6);
    return {x, y, x + w, y + S(28)};
}
static int recentAt(POINT p) {
    RECT c = resumeRect();
    if (!g.doc && PtInRect(&c, p)) return kResumeRow;
    for (int i = 0; !g.doc && i < recentRows(); i++) {
        RECT r = recentRect(i);
        if (PtInRect(&r, p)) return i;
    }
    return -1;
}

static void paintStart(HDC dc) {
    SIZE v = viewSize();
    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, g.font);
    SetTextColor(dc, RGB(105, 110, 120));
    const wchar_t* hint = L"將 PDF 拖曳到這裡,或按 Ctrl+O 開啟檔案";
    int n = recentRows();
    {
        using namespace Gdiplus;
        RECT r = resumeRect();
        RECT t{r.left + S(30), r.top, r.right, r.bottom};
        SetTextColor(dc, g.recentHover == kResumeRow ? RGB(30, 80, 180) : RGB(80, 85, 96));
        DrawTextW(dc, L"啟動時繼續上次開啟的檔案", -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SetTextColor(dc, RGB(105, 110, 120));
        int d = S(14), x = r.left + S(8), y = (r.top + r.bottom - d) / 2;
        fill(dc, {x, y, x + d, y + d}, g.resume ? RGB(50, 110, 220) : RGB(150, 155, 165));
        if (!g.resume) {
            fill(dc, {x + 1, y + 1, x + d - 1, y + d - 1}, RGB(250, 250, 251));
        } else {
            Graphics gr(dc);
            gr.SetSmoothingMode(SmoothingModeAntiAlias);
            Pen pen(Gdiplus::Color(255, 255, 255, 255), 1.8f * g.dpi / 96);
            PointF tick[] = {{x + d * .22f, y + d * .52f}, {x + d * .42f, y + d * .72f}, {x + d * .78f, y + d * .28f}};
            gr.DrawLines(&pen, tick, 3);
        }
    }
    if (!n) {
        RECT t{0, v.cy / 2 - S(30), v.cx, v.cy};
        DrawTextW(dc, hint, -1, &t, DT_CENTER | DT_TOP | DT_NOPREFIX);
        return;
    }
    RECT first = recentRect(0), last = recentRect(n - 1);
    RECT t{0, first.top - S(80), v.cx, first.top - S(50)};
    DrawTextW(dc, hint, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    RECT head{first.left + S(14), first.top - S(32), first.right, first.top - S(4)};
    SelectObject(dc, g.bold);
    DrawTextW(dc, L"最近開啟", -1, &head, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    fill(dc, {first.left, first.top, last.right, last.bottom}, RGB(250, 250, 251));
    for (int i = 0; i < n; i++) {
        RECT r = recentRect(i);
        if (i == g.recentHover) fill(dc, r, RGB(222, 233, 252));
        if (i) fill(dc, {r.left + S(14), r.top, r.right - S(14), r.top + 1}, RGB(228, 230, 235));
        RECT a{r.left + S(14), r.top + S(5), r.right - S(14), r.top + S(24)}, b{a.left, a.bottom, a.right, r.bottom - S(4)};
        SelectObject(dc, g.font);
        SetTextColor(dc, RGB(35, 38, 45));
        DrawTextW(dc, g.recent[i].name.c_str(), -1, &a, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SetTextColor(dc, RGB(140, 145, 155));
        DrawTextW(dc, recentPlace(g.recent[i]).c_str(), -1, &b, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_PATH_ELLIPSIS);
    }
}

static void paintView(HDC dc) {
    SIZE v = viewSize();
    RECT all{0, 0, v.cx, v.cy};
    fill(dc, all, RGB(225, 227, 231));
    if (!g.doc) {
        paintStart(dc);
        return;
    }
    HDC mem = CreateCompatibleDC(dc);
    ULONGLONG start = GetTickCount64();
    size_t visible = 0;
    bool pending = false;
    TextPos a, b;
    if (hasSelection()) selection(a, b);
    COLORREF selColor = g.hlMode ? kColors[g.color].rgb : RGB(50, 120, 230);
    for (int p = pageAtY(g.sy); p < g.doc->pageCount() && g.top[p] < g.sy + v.cy; p++) {
        POINT o = pageOrigin(p);
        int w = pageW(p), h = pageH(p);
        RECT pr{o.x, o.y, o.x + w, o.y + h};
        fill(dc, pr, RGB(255, 255, 255));
        int x0 = max(0, (int)-o.x) / kTile, y0 = max(0, (int)-o.y) / kTile;
        for (int ty = y0; ty * kTile < h && o.y + ty * kTile < v.cy; ty++)
            for (int tx = x0; tx * kTile < w && o.x + tx * kTile < v.cx; tx++) {
                Tile* t = findTile(p, tx, ty);
                // 每次重畫最多花約 30ms 產生新圖塊,其餘留到下一次,捲動才不會卡住
                bool time = GetTickCount64() - start < 30;
                if (!t && time) t = newTile(p, tx, ty);
                if (t && t->stale && time) renderTile(*t);
                if (!t || t->stale) pending = true;
                if (!t) continue;
                visible++;
                SelectObject(mem, t->bmp);
                BitBlt(dc, o.x + tx * kTile, o.y + ty * kTile, t->w, t->h, mem, 0, 0, SRCCOPY);
            }
        if (hasSelection() && p >= a.page && p <= b.page)
            for (auto& r : selectionRects(p, a, b)) tint(dc, toView(p, r), selColor, g.hlMode ? 130 : 80);
        if (g.drag == App::Area && p == g.areaPage) {
            RECT r = areaRect();
            OffsetRect(&r, o.x, o.y);
            tint(dc, r, selColor, 130);
        }
        if (g.doc->bookmarkAt(p) >= 0) {  // 頁面右上角的書籤緞帶
            using namespace Gdiplus;
            Graphics gr(dc);
            gr.SetSmoothingMode(SmoothingModeAntiAlias);
            int l = o.x + w - S(40), t = max((int)o.y, -S(2)), rw = S(16), rh = S(26);
            Point pts[] = {{l, t}, {l + rw, t}, {l + rw, t + rh}, {l + rw / 2, t + rh - S(7)}, {l, t + rh}};
            SolidBrush br(Gdiplus::Color(235, 220, 60, 60));
            if (t < o.y + h - rh) gr.FillPolygon(&br, pts, 5);
        }
    }
    DeleteDC(mem);
    trimTiles(visible);
    if (pending) PostMessageW(g.view, WM_APP, 0, 0);  // 等 EndPaint 之後再要求重畫
}

static void buffered(HWND h, const RECT& r, void (*paint)(HDC)) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, max(1L, r.right), max(1L, r.bottom));
    HGDIOBJ old = SelectObject(mem, bmp);
    paint(mem);
    BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

// ---- 螢光筆 ----

static void pagesChanged(const std::vector<int>& pages) {
    for (auto& t : g.tiles)
        if (std::find(pages.begin(), pages.end(), t.page) != pages.end()) t.stale = true;
    InvalidateRect(g.view, nullptr, FALSE);
    updateTitle();
}

static void clearSelection() {
    g.anchor = g.caret = {};
    InvalidateRect(g.view, nullptr, FALSE);
}

static void highlightSelection(int color) {
    if (!hasSelection()) return;
    TextPos a, b;
    selection(a, b);
    std::vector<PdfDoc::NewHighlight> items;
    std::vector<int> pages;
    for (int p = a.page; p <= b.page; p++) {
        items.push_back({p, selectionRects(p, a, b)});
        pages.push_back(p);
    }
    clearSelection();
    if (g.doc->addHighlights(items, kColors[color].rgb)) pagesChanged(pages);
}

static void highlightArea() {
    RECT r = areaRect();
    if (r.right - r.left < S(4) || r.bottom - r.top < S(4)) return;
    double x1, y1, x2, y2;
    toPage(g.areaPage, {r.left, r.top}, x1, y1);
    toPage(g.areaPage, {r.right, r.bottom}, x2, y2);
    FS_RECTF f{(float)min(x1, x2), (float)max(y1, y2), (float)max(x1, x2), (float)min(y1, y2)};
    if (g.doc->addHighlights({{g.areaPage, {f}}}, kColors[g.color].rgb)) pagesChanged({g.areaPage});
}

static void copySelection() {
    if (!hasSelection()) return;
    TextPos a, b;
    selection(a, b);
    std::wstring s = g.doc->text(a, b);
    if (!OpenClipboard(g.main)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(h), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    CloseClipboard();
}

// ---- 檔案 ----

struct InputArgs { const wchar_t *title, *prompt; bool password; std::wstring value; };

static INT_PTR CALLBACK inputProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INITDIALOG) {
        auto* a = (InputArgs*)l;
        SetWindowLongPtrW(d, DWLP_USER, l);
        SetWindowTextW(d, a->title);
        SetDlgItemTextW(d, IDC_PROMPT, a->prompt);
        if (a->password) SendDlgItemMessageW(d, IDC_EDIT, EM_SETPASSWORDCHAR, 0x25CF, 0);
        SetDlgItemTextW(d, IDC_EDIT, a->value.c_str());
        SendDlgItemMessageW(d, IDC_EDIT, EM_SETSEL, 0, -1);
        SetFocus(GetDlgItem(d, IDC_EDIT));
        return FALSE;
    }
    if (m == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) {
        wchar_t b[256];
        GetDlgItemTextW(d, IDC_EDIT, b, 256);
        ((InputArgs*)GetWindowLongPtrW(d, DWLP_USER))->value = b;
        EndDialog(d, LOWORD(w) == IDOK);
        return TRUE;
    }
    return FALSE;
}
static bool input(InputArgs& a) {
    return DialogBoxParamW(g.inst, MAKEINTRESOURCEW(IDD_INPUT), g.main, inputProc, (LPARAM)&a) == 1;
}

static std::wstring baseName(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}

static void afterReload() {  // 文件重新載入後,頁面內容可能不同,全部重畫
    dropTiles();
    clearSelection();
    updateTitle();
}

static void reportSave(PdfDoc::SaveResult r) {
    if (r == PdfDoc::SaveResult::WriteFailed)
        MessageBoxW(g.main, L"無法產生 PDF 檔案,請確認磁碟空間是否足夠。", kTitle, MB_ICONERROR);
    if (r == PdfDoc::SaveResult::BookmarksFailed)
        MessageBoxW(g.main, L"無法把書籤寫進這份 PDF(可能是檔案結構特殊、有數位簽章,或磁碟空間不足),原檔沒有變動。\n\n"
                            L"若要先保存螢光筆標記,請把書籤改回原狀後再儲存。", kTitle, MB_ICONERROR);
}

static int findTab(const std::wstring& path);

// ---- 最近開啟的紀錄 ----

static const wchar_t* kKey = L"Software\\PDFReader";
constexpr size_t kMaxRecent = 15;

static bool samePath(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

static std::vector<std::wstring> splitLines(const std::wstring& s) {
    std::vector<std::wstring> v;
    for (size_t i = 0, e; i < s.size(); i = e + 1) {
        e = min(s.find(L'\n', i), s.size());
        if (e > i) v.push_back(s.substr(i, e - i));
    }
    return v;
}
static std::vector<std::wstring> loadLines(const wchar_t* value) {
    DWORD sz = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, value, RRF_RT_REG_SZ, nullptr, nullptr, &sz)) return {};
    std::wstring s(sz / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, value, RRF_RT_REG_SZ, nullptr, &s[0], &sz)) return {};
    return splitLines(s.c_str());
}

// 每行一個檔案:本機為完整路徑,雲端為「drive:識別碼|檔名」
static std::vector<Recent> loadFiles(const wchar_t* value) {
    std::vector<Recent> v;
    for (auto& l : loadLines(value)) {
        size_t bar = l.find(L'|');
        if (l.compare(0, 6, L"drive:")) v.push_back({l, baseName(l), {}});
        else if (bar != std::wstring::npos) v.push_back({L"", l.substr(bar + 1), narrow(l.substr(6, bar - 6))});
    }
    return v;
}
static void storeFiles(const wchar_t* value, const std::vector<Recent>& files) {
    std::wstring all;
    for (auto& o : files) {
        std::wstring name = o.name;
        std::replace(name.begin(), name.end(), L'\n', L' ');
        all += (o.path.empty() ? L"drive:" + widen(o.driveId) + L"|" + name : o.path) + L"\n";
    }
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, value, REG_SZ, all.c_str(), (DWORD)(all.size() + 1) * sizeof(wchar_t));
}
static void loadRecent() { g.recent = loadFiles(L"Recent"); }

// 移除 r,再視需要放到最前面。先重新讀取,才不會蓋掉其他視窗的紀錄。
static void updateRecent(const Recent& r, bool add) {
    loadRecent();
    auto same = [&](const Recent& o) { return r.path.empty() ? o.driveId == r.driveId : samePath(o.path, r.path); };
    g.recent.erase(std::remove_if(g.recent.begin(), g.recent.end(), same), g.recent.end());
    if (add) g.recent.insert(g.recent.begin(), r);
    if (g.recent.size() > kMaxRecent) g.recent.resize(kMaxRecent);
    storeFiles(L"Recent", g.recent);
    InvalidateRect(g.view, nullptr, FALSE);
}
static Recent describe(const Tab& t) { return {t.path, t.name, t.path.empty() ? t.drive.id : ""}; }
static void rememberFile() {
    if (!g.restoring) updateRecent(describe(g), true);
}

static bool saveTo(const std::wstring& target) {
    int other = findTab(target);
    if (other >= 0 && other != g.active) {
        MessageBoxW(g.main, L"這個檔案正在另一個分頁中開啟,請先關閉該分頁,或改用其他檔名。", kTitle, MB_ICONEXCLAMATION);
        return false;
    }
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    auto r = g.doc->save(target);
    if (r == PdfDoc::SaveResult::Ok) {
        g.path = target;
        g.name = baseName(target);
        rememberFile();
    }
    afterReload();
    reportSave(r);
    if (r == PdfDoc::SaveResult::ReplaceFailed)
        MessageBoxW(g.main, L"無法寫入目標檔案,可能是唯讀或正被其他程式使用。\n\n標記仍保留在畫面上,請用 Ctrl+Shift+S 另存新檔。", kTitle, MB_ICONERROR);
    return r == PdfDoc::SaveResult::Ok;
}

static bool saveAs() {
    if (!g.doc) return false;
    std::wstring n = g.name;
    for (auto& c : n)
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    wchar_t f[32768];
    lstrcpynW(f, n.c_str(), 200);
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = g.main;
    o.lpstrFilter = L"PDF 檔案 (*.pdf)\0*.pdf\0";
    o.lpstrFile = f;
    o.nMaxFile = 32768;
    o.lpstrDefExt = L"pdf";
    o.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    return GetSaveFileNameW(&o) && saveTo(f);
}

static bool saveToDrive() {
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    auto r = g.doc->save(tempPdfPath(), true);
    reportSave(r);
    bool ok = r == PdfDoc::SaveResult::Ok;
    ok = ok && uploadDriveFile(g.main, g.drive, g.doc->backing());
    if (!ok) g.doc->markDirty();  // 還沒進到雲端,關閉前仍要提醒
    afterReload();
    return ok;
}

static bool save() {
    if (!g.doc) return false;
    if (!g.doc->dirty()) return true;
    return g.path.empty() ? saveToDrive() : saveTo(g.path);
}

// 有未儲存的標記時詢問;回傳 false 表示使用者取消
static bool confirmDiscard() {
    if (!g.doc || !g.doc->dirty()) return true;
    int r = MessageBoxW(g.main, (L"是否儲存「" + g.name + L"」的變更?").c_str(), kTitle, MB_YESNOCANCEL | MB_ICONQUESTION);
    return r == IDNO || (r == IDYES && save());
}

// ---- 側邊欄:目錄與書籤 ----

constexpr COLORREF kSideColor = RGB(247, 248, 250);
constexpr LPARAM kNoTarget = -1;  // TreeView 項目資料:>= 0 為目錄索引,<= -2 為書籤(-2 - 索引)

static HTREEITEM addNode(HTREEITEM parent, const std::wstring& text, LPARAM data) {
    TVINSERTSTRUCTW t{};
    t.hParent = parent;
    t.hInsertAfter = TVI_LAST;
    t.item.mask = TVIF_TEXT | TVIF_PARAM;
    t.item.pszText = (LPWSTR)text.c_str();
    t.item.lParam = data;
    return (HTREEITEM)SendMessageW(g.tree, TVM_INSERTITEMW, 0, (LPARAM)&t);
}

static bool expanded(HTREEITEM h) { return TreeView_GetItemState(g.tree, h, TVIS_EXPANDED) & TVIS_EXPANDED; }

static void refreshBookmarks(bool open = true) {
    SendMessageW(g.tree, WM_SETREDRAW, FALSE, 0);
    while (HTREEITEM c = TreeView_GetChild(g.tree, g.treeMarks)) TreeView_DeleteItem(g.tree, c);
    auto& marks = g.doc->bookmarks();
    for (size_t i = 0; i < marks.size(); i++) addNode(g.treeMarks, marks[i].title, -2 - (LPARAM)i);
    if (marks.empty()) addNode(g.treeMarks, L"按 Ctrl+B 加入目前頁面", kNoTarget);
    if (open) TreeView_Expand(g.tree, g.treeMarks, TVE_EXPAND);
    SendMessageW(g.tree, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g.tree, nullptr, TRUE);
}

static void rebuildTree() {
    SendMessageW(g.tree, WM_SETREDRAW, FALSE, 0);
    g.treeItems.clear();
    g.treeCurrent = nullptr;
    g.pinned = -1;
    TreeView_DeleteAllItems(g.tree);
    g.treeMarks = addNode(TVI_ROOT, kBookmarkGroup, kNoTarget);
    auto& items = g.doc->outline();
    HTREEITEM root = g.treeRoot = addNode(TVI_ROOT, L"目錄", kNoTarget);
    std::vector<HTREEITEM> parents{root};
    for (size_t i = 0; i < items.size(); i++) {
        parents.resize(min((size_t)items[i].depth, parents.size() - 1) + 1);
        parents.push_back(addNode(parents.back(), items[i].title.empty() ? L"(未命名)" : items[i].title, (LPARAM)i));
        g.treeItems.push_back(parents.back());
    }
    if (items.empty()) addNode(root, L"這份 PDF 沒有目錄", kNoTarget);
    for (size_t i = 0; i < items.size(); i++)
        if (g.expanded.size() == items.size() ? (bool)g.expanded[i] : items[i].open) TreeView_Expand(g.tree, g.treeItems[i], TVE_EXPAND);
    if (g.outlineOpen) TreeView_Expand(g.tree, root, TVE_EXPAND);
    SendMessageW(g.tree, WM_SETREDRAW, TRUE, 0);
    refreshBookmarks(g.marksOpen);
    TreeView_EnsureVisible(g.tree, g.treeMarks);
    markCurrentChapter();
}

// 標示目前讀到的章節;所屬上層收合時改標示看得見的那一層
static void markCurrentChapter() {
    if (!g.doc || !sidebarW() || g.treeItems.size() != g.doc->outline().size()) return;
    int line = g.sy + viewSize().cy / 3, page = pageAtY(line), offset = line - g.top[page];  // 與頁碼顯示的判斷一致
    auto& items = g.doc->outline();
    int best = -1, bestY = 0;
    for (int i = 0; i < (int)items.size(); i++) {
        auto& it = items[i];
        if (it.page < 0 || it.page > page) continue;
        int x, y = 0;
        if (it.page == page && !std::isnan(it.y)) {
            FPDF_PageToDevice(g.doc->page(page), 0, 0, pageW(page), pageH(page), 0, std::isnan(it.x) ? 0 : it.x, it.y, &x, &y);
            y = max(0, min(y, pageH(page)));
            if (y > offset) continue;
        }
        bool better = best < 0 || it.page > items[best].page;
        if (!better && it.page == items[best].page)  // 先前的頁取最後一節;本頁同位置則取較深的層級
            better = page != it.page || y > bestY || (y == bestY && it.depth > items[best].depth);
        if (better) {
            best = i;
            bestY = y;
        }
    }
    if (g.pinned >= 0 && g.pinnedY == g.sy) best = g.pinned;
    HTREEITEM h = best >= 0 ? g.treeItems[best] : nullptr;
    for (HTREEITEM p = h; p && (p = TreeView_GetParent(g.tree, p));)
        if (!expanded(p)) h = p;
    if (h == g.treeCurrent) return;
    g.treeCurrent = h;
    InvalidateRect(g.tree, nullptr, FALSE);
    POINT c;
    RECT r;
    GetCursorPos(&c);
    GetWindowRect(g.tree, &r);
    if (h && !PtInRect(&r, c)) TreeView_EnsureVisible(g.tree, h);  // 使用者正在瀏覽目錄時不要捲動
}

static LPARAM nodeData(HTREEITEM h) {
    TVITEMW it{};
    it.mask = TVIF_PARAM;
    it.hItem = h;
    return h && SendMessageW(g.tree, TVM_GETITEMW, 0, (LPARAM)&it) ? it.lParam : kNoTarget;
}

static int nodePage(LPARAM d) {
    if (d >= 0 && d < (LPARAM)g.doc->outline().size()) return g.doc->outline()[d].page;
    if (d <= -2 && -2 - d < (LPARAM)g.doc->bookmarks().size()) return g.doc->bookmarks()[-2 - d].page;
    return -1;
}

static std::wstring nodeText(HTREEITEM h) {
    wchar_t b[512] = L"";
    TVITEMW it{};
    it.mask = TVIF_TEXT;
    it.hItem = h;
    it.pszText = b;
    it.cchTextMax = 512;
    SendMessageW(g.tree, TVM_GETITEMW, 0, (LPARAM)&it);
    return b;
}

// 自行繪製每一列:展開箭頭、標題(過長以…省略)、右側頁碼
static void drawNode(const NMTVCUSTOMDRAW& cd) {
    using namespace Gdiplus;
    HTREEITEM h = (HTREEITEM)cd.nmcd.dwItemSpec;
    HDC dc = cd.nmcd.hdc;
    RECT row, label;
    if (!TreeView_GetItemRect(g.tree, h, &row, FALSE) || !TreeView_GetItemRect(g.tree, h, &label, TRUE)) return;
    LPARAM data = nodeData(h);
    bool header = !TreeView_GetParent(g.tree, h), mark = data <= -2, hint = !header && data == kNoTarget;
    bool current = h == g.treeCurrent && !header;
    bool selected = (cd.nmcd.uItemState & CDIS_SELECTED) && GetFocus() == g.tree;
    bool hot = (cd.nmcd.uItemState & CDIS_HOT) && !hint;
    fill(dc, row, current ? RGB(222, 233, 252) : selected ? RGB(228, 231, 236) : hot ? RGB(236, 238, 242) : kSideColor);
    if (current) fill(dc, {row.left, row.top, row.left + S(3), row.bottom}, RGB(50, 110, 220));
    if (header && h != g.treeMarks) fill(dc, {row.left + S(10), row.top, row.right - S(10), row.top + 1}, RGB(214, 217, 222));

    // TreeView 的緩衝 DC 可能有座標位移,Graphics 存在期間用 GDI 畫字會畫到錯的位置,因此必須先釋放
    std::unique_ptr<Graphics> gr(new Graphics(dc));
    gr->SetSmoothingMode(SmoothingModeAntiAlias);
    REAL cx = (REAL)(label.left - S(10)), cy = (row.top + row.bottom) / 2.0f, u = g.dpi / 96.0f;
    if (mark) {
        PointF p[] = {{cx - 4 * u, cy - 6 * u}, {cx + 4 * u, cy - 6 * u}, {cx + 4 * u, cy + 6 * u}, {cx, cy + 3 * u}, {cx - 4 * u, cy + 6 * u}};
        SolidBrush br(Gdiplus::Color(255, 220, 60, 60));
        gr->FillPolygon(&br, p, 5);
    } else if (!hint && TreeView_GetChild(g.tree, h)) {
        PointF closed[] = {{cx - 2 * u, cy - 4 * u}, {cx + 2 * u, cy}, {cx - 2 * u, cy + 4 * u}};
        PointF open[] = {{cx - 4 * u, cy - 2 * u}, {cx, cy + 2 * u}, {cx + 4 * u, cy - 2 * u}};
        Pen pen(Gdiplus::Color(255, 120, 126, 138), 1.5f * u);
        gr->DrawLines(&pen, expanded(h) ? open : closed, 3);
    }
    gr.reset();

    SetBkMode(dc, TRANSPARENT);
    RECT text{label.left, row.top, row.right - S(10), row.bottom};
    int page = nodePage(data);
    if (page >= 0) {
        std::wstring n = std::to_wstring(page + 1);
        SelectObject(dc, g.font);
        SIZE sz;
        GetTextExtentPoint32W(dc, n.c_str(), (int)n.size(), &sz);
        SetTextColor(dc, current ? RGB(50, 110, 220) : RGB(140, 145, 155));
        DrawTextW(dc, n.c_str(), -1, &text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        text.right -= sz.cx + S(10);
    }
    SelectObject(dc, header || current ? g.bold : g.font);
    SetTextColor(dc, current ? RGB(30, 80, 180) : header ? RGB(90, 96, 108) : hint ? RGB(150, 154, 163) : RGB(35, 38, 45));
    if (text.right > text.left)
        DrawTextW(dc, nodeText(h).c_str(), -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

static void styleTree() {
    if (!g.tree) return;
    SendMessageW(g.tree, WM_SETFONT, (WPARAM)g.font, FALSE);
    TreeView_SetItemHeight(g.tree, S(28));
    TreeView_SetIndent(g.tree, S(18));
    InvalidateRect(g.tree, nullptr, TRUE);
}

static void followNode(HTREEITEM h) {
    LPARAM d = nodeData(h);
    if (d >= 0 && d < (LPARAM)g.doc->outline().size() && g.doc->outline()[d].page >= 0) {
        goToItem(g.doc->outline()[d]);
        g.pinned = (int)d;
        g.pinnedY = g.sy;
        markCurrentChapter();
    }
    if (d <= -2 && -2 - d < (LPARAM)g.doc->bookmarks().size()) goToPage(g.doc->bookmarks()[-2 - d].page);
}

static void bookmarksChanged() {
    refreshBookmarks();
    InvalidateRect(g.view, nullptr, FALSE);
    updateTitle();
}

static void toggleBookmark(int page) {
    if (!g.doc->canBookmark()) {
        MessageBoxW(g.main, L"這份 PDF 有加密保護,無法加入書籤。", kTitle, MB_ICONINFORMATION);
        return;
    }
    g.doc->toggleBookmark(page);
    bookmarksChanged();
}

static void treeMenu(POINT screen) {
    TVHITTESTINFO ht{};
    ht.pt = screen;
    ScreenToClient(g.tree, &ht.pt);
    HTREEITEM h = TreeView_HitTest(g.tree, &ht);
    LPARAM d = nodeData(h);
    int i = (int)(-2 - d);
    if (d > -2 || i >= (int)g.doc->bookmarks().size()) return;
    TreeView_SelectItem(g.tree, h);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"重新命名…");
    AppendMenuW(m, MF_STRING, 2, L"移除書籤");
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, g.main, nullptr);
    DestroyMenu(m);
    if (id == 1) {
        InputArgs a{L"重新命名書籤", L"書籤名稱:", false, g.doc->bookmarks()[i].title};
        if (!input(a) || a.value.empty()) return;
        g.doc->renameBookmark(i, a.value);
        bookmarksChanged();
    }
    if (id == 2) toggleBookmark(g.doc->bookmarks()[i].page);
}

static void layoutChildren() {
    RECT r;
    GetClientRect(g.main, &r);
    int side = sidebarW(), h = max(0, (int)r.bottom - headerH());
    ShowWindow(g.tree, side ? SW_SHOWNA : SW_HIDE);
    if (side) MoveWindow(g.tree, 0, headerH(), side - splitterW(), h, TRUE);
    MoveWindow(g.view, side, headerH(), max(0, (int)r.right - side), h, TRUE);
    RECT strip{max(0, side - splitterW()), headerH(), side, r.bottom};
    InvalidateRect(g.main, &strip, TRUE);
    markCurrentChapter();
}

// 可用寬度改變後重新排版;「符合寬度」時一併調整縮放
static void relayout() {
    if (g.doc && g.fit) {
        double z = min(fitZoom(), max(1.5, g.zoom));
        if (z != g.zoom) setZoom(z, true, {0, 0});
    }
    layoutChildren();
}

static void showSidebar(bool on) {
    g.sidebar = on;
    DWORD v = on;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\PDFReader", L"Sidebar", REG_DWORD, &v, sizeof v);
    if (!on && GetFocus() == g.tree) SetFocus(g.main);
    relayout();
    refreshToolbar();
}

// ---- 記住閱讀位置 ----

static const wchar_t* kPositions = L"Software\\PDFReader\\Positions";
constexpr DWORD kMaxPositions = 500;

// 只存檔案識別的雜湊值,登錄檔裡看不到檔名
static std::wstring positionKey() {
    std::wstring id = L"drive:" + widen(g.drive.id);
    if (!g.path.empty()) {
        id = g.path;
        CharLowerBuffW(&id[0], (DWORD)id.size());
    }
    std::string u = narrow(id);
    Hash h(BCRYPT_SHA256_ALGORITHM);
    h.add(u.data(), (DWORD)u.size());
    return widen(h.hex());
}

static void prunePositions() {  // 超過上限時刪除最久沒開的
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPositions, 0, KEY_READ | KEY_SET_VALUE, &k)) return;
    std::vector<std::pair<unsigned long long, std::wstring>> all;
    for (DWORD i = 0;; i++) {
        wchar_t name[128], data[256] = L"";
        DWORD n = 128, size = sizeof data - sizeof(wchar_t);
        LSTATUS e = RegEnumValueW(k, i, name, &n, nullptr, nullptr, (BYTE*)data, &size);
        if (e == ERROR_NO_MORE_ITEMS) break;
        if (e == ERROR_SUCCESS) all.emplace_back(wcstoull(data, nullptr, 10), name);
        else if (e != ERROR_MORE_DATA) break;
    }
    if (all.size() > kMaxPositions) {
        std::sort(all.begin(), all.end());
        for (size_t i = 0; i < all.size() - kMaxPositions; i++) RegDeleteValueW(k, all[i].second.c_str());
    }
    RegCloseKey(k);
}

// 以頁碼加頁內比例記錄,視窗大小或縮放不同時仍會回到同一處
static void capturePosition() {
    int p = pageAtY(g.sy + S(12));
    g.pos = {p, double(g.sy - g.top[p]) / pageH(p), (g.sx + viewSize().cx / 2.0) / g.contentW};
}

static void applyPosition() {
    if (g.fit) g.zoom = min(fitZoom(), max(1.5, g.zoom));
    dropTiles();
    layout();
    g.sy = g.top[g.pos.page] + (int)std::lround(g.pos.fy * pageH(g.pos.page));
    g.sx = (int)std::lround(g.pos.fx * g.contentW - viewSize().cx / 2.0);
    applyScroll();
}

static void savePosition() {
    std::wstring key;
    if (!g.doc || g.top.empty() || (key = positionKey()).empty()) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    capturePosition();
    wchar_t b[200];
    swprintf(b, 200, L"%llu %d %.5f %.5f %d %.4f", (unsigned long long)now.dwHighDateTime << 32 | now.dwLowDateTime, g.pos.page,
             g.pos.fy, g.pos.fx, (int)g.fit, g.zoom);
    RegSetKeyValueW(HKEY_CURRENT_USER, kPositions, key.c_str(), REG_SZ, b, (DWORD)(wcslen(b) + 1) * sizeof(wchar_t));
    prunePositions();
}

static void restorePosition() {
    wchar_t b[200];
    DWORD size = sizeof b;
    unsigned long long time;
    int p, fit;
    double fy, fx, zoom;
    if (RegGetValueW(HKEY_CURRENT_USER, kPositions, positionKey().c_str(), RRF_RT_REG_SZ, nullptr, b, &size) ||
        swscanf(b, L"%llu %d %lf %lf %d %lf", &time, &p, &fy, &fx, &fit, &zoom) != 6 || p < 0 || p >= g.doc->pageCount() ||
        !(std::fabs(fy) < 2) || !(fx >= 0 && fx <= 1))
        return;
    g.fit = fit != 0;
    if (!g.fit) g.zoom = max(kMinZoom, min(kMaxZoom, zoom));
    g.pos = {p, fy, fx};
    applyPosition();
}

// ---- 分頁 ----

static Tab& tabAt(int i) { return i == g.active ? g : g.tabs[i]; }

static int tabW() {
    RECT r;
    GetClientRect(g.main, &r);
    return max(S(90), min(S(220), (int)(r.right - S(34)) / max(1, (int)g.tabs.size())));  // 右側留給「+」
}
static void scrollTabs(int x) {
    RECT r;
    GetClientRect(g.main, &r);
    g.tabScroll = max(0, min(x, tabW() * (int)g.tabs.size() - (int)(r.right - S(34))));
}
static void showActiveTab() {
    RECT r;
    GetClientRect(g.main, &r);
    int l = g.active * tabW(), room = r.right - S(34);
    scrollTabs(max(l + tabW() - room, min(g.tabScroll, l)));
}
static RECT tabRect(int i) {  // i == 分頁數時為「+」按鈕
    RECT r;
    GetClientRect(g.main, &r);
    int n = (int)g.tabs.size(), w = tabW();
    if (i == n) {
        int x = min(n * w, (int)r.right - S(34));
        return {x, toolbarH(), x + S(34), headerH()};
    }
    return {i * w - g.tabScroll, toolbarH(), (i + 1) * w - g.tabScroll, headerH()};
}
static RECT closeRect(int i) {
    RECT r = tabRect(i);
    int y = (r.top + r.bottom) / 2;
    return {r.right - S(26), y - S(9), r.right - S(8), y + S(9)};
}
static int tabHit(POINT p, bool& close) {  // 沒有時回傳 -1
    close = false;
    if (p.y < toolbarH() || p.y >= headerH()) return -1;
    int n = (int)g.tabs.size();
    RECT r = tabRect(n);
    if (p.x >= r.left) return PtInRect(&r, p) ? n : -1;
    int i = (int)(p.x + g.tabScroll) / tabW();
    if (i >= n) return -1;
    r = closeRect(i);
    close = PtInRect(&r, p);
    return i;
}

// 把目前的分頁收進 g.tabs,之後要立刻載入另一個
static void parkTab() {
    if (!g.doc) return;
    if (GetCapture()) ReleaseCapture();
    savePosition();
    g.expanded.clear();
    for (auto h : g.treeItems) g.expanded.push_back(expanded(h));
    g.marksOpen = expanded(g.treeMarks);
    g.outlineOpen = expanded(g.treeRoot);
    g.tabs[g.active] = std::move(static_cast<Tab&>(g));
    static_cast<Tab&>(g) = Tab{};
}

// 記下所有分頁,供下次啟動時還原;最後再列一次目前的檔案,讓它成為使用中的分頁
static void saveSession() {
    if (!g.resume || !g.doc || g.restoring) return;
    std::vector<Recent> v;
    for (int i = 0; i < (int)g.tabs.size(); i++) v.push_back(describe(tabAt(i)));
    v.push_back(describe(g));
    storeFiles(L"Session", v);
}

static void setResume(bool on) {
    g.resume = on;
    DWORD v = on;
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, L"Resume", REG_DWORD, &v, sizeof v);
    if (on) saveSession();
    else RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, L"Session");
    InvalidateRect(g.view, nullptr, FALSE);
}

static void showTab() {  // g 的內容換成另一份文件之後
    dropTiles();
    g.treeItems.clear();
    layout();
    rebuildTree();
    layoutChildren();
    showActiveTab();
    updateTitle();
    saveSession();  // 每次換分頁都更新,程式異常結束時也能還原
}

static void activateTab(int i) {
    if (i == g.active || i < 0 || i >= (int)g.tabs.size()) return;
    parkTab();
    g.active = i;
    static_cast<Tab&>(g) = std::move(g.tabs[i]);
    showTab();
    applyPosition();
}

static void moveTab(int to) {
    if (to == g.active || to < 0 || to >= (int)g.tabs.size()) return;
    Tab t = std::move(g.tabs[g.active]);
    g.tabs.erase(g.tabs.begin() + g.active);
    g.tabs.insert(g.tabs.begin() + to, std::move(t));
    g.active = to;
    showActiveTab();
    refreshToolbar();
}

static void closeTab(int i) {
    if (g.tabs.size() < 2) {
        SendMessageW(g.main, WM_CLOSE, 0, 0);
        return;
    }
    if (tabAt(i).doc->dirty()) activateTab(i);  // 詢問是否儲存時,讓使用者看到是哪一份
    if (i != g.active) {
        g.tabs.erase(g.tabs.begin() + i);
        if (i < g.active) g.active--;
        relayout();
        showActiveTab();
        refreshToolbar();
        saveSession();
        return;
    }
    if (!confirmDiscard()) return;
    parkTab();
    g.tabs.erase(g.tabs.begin() + i);
    g.active = min(i, (int)g.tabs.size() - 1);
    static_cast<Tab&>(g) = std::move(g.tabs[g.active]);
    showTab();
    applyPosition();
}

static bool confirmAll() {  // 逐一詢問有未儲存變更的分頁
    if (!confirmDiscard()) return false;
    int first = g.active;
    for (int i = 0; i < (int)g.tabs.size(); i++) {
        if (i == first || !tabAt(i).doc->dirty()) continue;
        activateTab(i);
        if (!confirmDiscard()) return false;
    }
    activateTab(first);
    return true;
}

static int findTab(const std::wstring& path) {
    for (int i = 0; i < (int)g.tabs.size(); i++)
        if (!path.empty() && samePath(tabAt(i).path, path)) return i;
    return -1;
}

// 在新分頁開啟;已經開啟的檔案則切換過去
static bool openPath(const std::wstring& file, const std::wstring& name, bool temporary, const DriveFile& drive = {}) {
    if (int i = temporary ? -1 : findTab(file); i >= 0) {
        activateTab(i);
        rememberFile();
        return true;
    }
    auto doc = std::make_unique<PdfDoc>();
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    unsigned long e = doc->open(file, "", temporary);
    for (bool again = false; e == FPDF_ERR_PASSWORD; again = true) {
        InputArgs a{L"需要密碼", again ? L"密碼不正確,請再試一次:" : L"這份 PDF 受密碼保護,請輸入密碼:", true, {}};
        if (!input(a)) break;
        char u[1024] = "";
        WideCharToMultiByte(CP_UTF8, 0, a.value.c_str(), -1, u, sizeof u, nullptr, nullptr);
        e = doc->open(file, u, temporary);
    }
    if (e != FPDF_ERR_SUCCESS) {
        if (temporary) DeleteFileW(file.c_str());
        if (e != FPDF_ERR_PASSWORD)
            MessageBoxW(g.main, (e == FPDF_ERR_FILE ? L"無法讀取檔案:\n" + name : L"這不是有效的 PDF,或檔案已損毀:\n" + name).c_str(),
                        kTitle, MB_ICONERROR);
        return false;
    }
    parkTab();
    g.tabs.emplace_back();
    g.active = (int)g.tabs.size() - 1;
    g.doc = std::move(doc);
    g.path = temporary ? L"" : file;
    g.name = name;
    g.drive = drive;
    g.zoom = min(fitZoom(), 1.5);
    showTab();
    restorePosition();
    rememberFile();
    return true;
}

static std::wstring fullPath(const std::wstring& f) {
    std::vector<wchar_t> b(32768);
    DWORD n = GetFullPathNameW(f.c_str(), (DWORD)b.size(), b.data(), nullptr);
    return n && n < b.size() ? b.data() : f;
}

static void openFiles(const std::vector<std::wstring>& files) {
    for (auto& f : files) openPath(fullPath(f), baseName(f), false);
}

// 正在顯示對話框、選單或拖曳時不能換分頁,稍後再試
static void openIncoming() {
    GUITHREADINFO t{sizeof t};
    GetGUIThreadInfo(GetCurrentThreadId(), &t);
    if (!IsWindowEnabled(g.main) || GetCapture() || (t.flags & (GUI_INMENUMODE | GUI_INMOVESIZE | GUI_POPUPMENUMODE))) {
        SetTimer(g.main, 2, 300, nullptr);
        return;
    }
    KillTimer(g.main, 2);
    std::vector<std::wstring> files;
    files.swap(g.incoming);
    openFiles(files);
}

static void openDialog(const wchar_t* folder = nullptr) {
    wchar_t f[32768] = L"";
    OPENFILENAMEW o{sizeof o};
    o.hwndOwner = g.main;
    o.lpstrFilter = L"PDF 檔案 (*.pdf)\0*.pdf\0所有檔案\0*.*\0";
    o.lpstrFile = f;
    o.nMaxFile = 32768;
    o.lpstrInitialDir = folder;
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameW(&o)) {
        if (CommDlgExtendedError() == FNERR_BUFFERTOOSMALL) MessageBoxW(g.main, L"一次選取的檔案太多,請分批開啟。", kTitle, MB_ICONINFORMATION);
        return;
    }
    // 選一個時是完整路徑;選多個時是資料夾,後面接著各個檔名
    std::vector<std::wstring> files;
    std::wstring dir = f;
    for (wchar_t* n = f + dir.size() + 1; *n; n += wcslen(n) + 1)
        files.push_back(dir + (dir.back() == L'\\' ? L"" : L"\\") + n);
    if (files.empty()) files.push_back(dir);
    openFiles(files);
}

// 找不到雲端硬碟電腦版時,說明兩種連接方式。回傳 true 表示要使用自己的 OAuth 用戶端。
static bool chooseDriveMethod() {
    const TASKDIALOG_BUTTON b[] = {
        {100, L"使用 Google 雲端硬碟電腦版(建議)\n開啟 Google 官方下載頁。安裝並登入後,再按一次「Google 雲端」即可選檔,儲存會自動同步。"},
        {101, L"使用自己的 OAuth 用戶端(進階)\n不必安裝其他軟體,但需要在 Google Cloud 建立專案並設定。"}};
    TASKDIALOGCONFIG c{};
    c.cbSize = sizeof c;
    c.hwndParent = g.main;
    c.hInstance = g.inst;
    c.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    c.pszWindowTitle = kTitle;
    c.pszMainInstruction = L"連接 Google 雲端硬碟";
    c.pszContent = L"找不到執行中的 Google 雲端硬碟電腦版。如果已經安裝,請先啟動並登入。";
    c.cButtons = 2;
    c.pButtons = b;
    c.nDefaultButton = 100;
    int id = 0;
    if (FAILED(TaskDialogIndirect(&c, &id, nullptr, nullptr))) return false;
    if (id == 100) ShellExecuteW(g.main, L"open", L"https://www.google.com/drive/download/", nullptr, nullptr, SW_SHOWNORMAL);
    return id == 101;
}

static void updateApp() {
    std::wstring setup;
    if (!downloadUpdate(g.main, setup)) return;
    if (!confirmAll()) {
        DeleteFileW(setup.c_str());
        return;
    }
    // 更新完成後重新開啟所有本機檔案;最後再列一次目前的檔案,讓它成為使用中的分頁
    std::wstring list;
    for (int i = 0; i < (int)g.tabs.size(); i++)
        if (!tabAt(i).path.empty()) list += tabAt(i).path + L"\n";
    list += g.path;
    if (!list.empty())
        RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\PDFReader", L"Reopen", REG_SZ, list.c_str(), (DWORD)(list.size() + 1) * sizeof(wchar_t));
    if ((INT_PTR)ShellExecuteW(g.main, L"open", setup.c_str(), L"/S /UPDATE", nullptr, SW_SHOWNORMAL) > 32) DestroyWindow(g.main);
    else MessageBoxW(g.main, L"無法啟動安裝程式。", kTitle, MB_ICONERROR);
}

static bool showDriveTab(const std::string& id) {
    for (int i = 0; i < (int)g.tabs.size(); i++)
        if (tabAt(i).path.empty() && tabAt(i).drive.id == id) {
            activateTab(i);
            rememberFile();
            return true;
        }
    return false;
}

static void openFromDrive() {
    bool setup = GetKeyState(VK_SHIFT) < 0;  // 按住 Shift:重新設定 OAuth 用戶端
    if (!setup && !driveLoggedIn()) {
        std::wstring folder = driveDesktopFolder();
        if (!folder.empty()) {
            openDialog(folder.c_str());
            return;
        }
        if (!chooseDriveMethod()) return;
    }
    DriveFile f;
    if (!pickDriveFile(g.main, f)) return;
    if (showDriveTab(f.id)) DeleteFileW(f.tempPath.c_str());  // 已經開啟
    else openPath(f.tempPath, f.name, true, f);
}

static void openRecent(Recent r) {
    if (r.path.empty()) {
        if (showDriveTab(r.driveId)) return;
        DriveFile f;
        f.id = r.driveId;
        f.name = r.name;
        if (downloadDriveFile(g.main, f)) openPath(f.tempPath, f.name, true, f);
        return;
    }
    if (findTab(r.path) < 0 && GetFileAttributesW(r.path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (MessageBoxW(g.main, (L"找不到檔案,可能已經移動、改名或刪除,或所在的磁碟機尚未連接:\n" + r.path + L"\n\n要從最近開啟的紀錄中移除嗎?").c_str(),
                        kTitle, MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES)
            updateRecent(r, false);
        return;
    }
    openPath(r.path, r.name, false);
}

static void restoreSession() {
    g.restoring = true;
    std::wstring missing;
    std::vector<Recent> failed;
    for (auto& r : loadFiles(L"Session")) {
        auto same = [&](const Recent& o) { return o.path == r.path && o.driveId == r.driveId; };
        if (std::any_of(failed.begin(), failed.end(), same)) continue;
        bool gone = r.path.empty() ? !driveLoggedIn() : GetFileAttributesW(r.path.c_str()) == INVALID_FILE_ATTRIBUTES;
        if (gone) missing += L"\n" + (r.path.empty() ? r.name : r.path);
        size_t before = g.tabs.size();
        if (!gone) openRecent(r);
        bool open = r.path.empty() ? showDriveTab(r.driveId) : findTab(r.path) >= 0;
        if (g.tabs.size() == before && !open) failed.push_back(r);
    }
    g.restoring = false;
    if (!missing.empty())
        MessageBoxW(g.main, (L"上次開啟的部分檔案現在找不到,可能已經移動、刪除,或所在的磁碟機尚未連接:\n" + missing).c_str(), kTitle, MB_ICONINFORMATION);
}

static std::wstring shorten(const std::wstring& s, size_t n) {  // 省略中間,並避免 & 被當成選單快速鍵
    std::wstring t = s.size() <= n ? s : s.substr(0, n / 2) + L"…" + s.substr(s.size() - n / 2), out;
    for (auto c : t) out += c == L'&' ? L"&&" : std::wstring(1, c);
    return out;
}

static void recentMenu() {
    loadRecent();
    HMENU m = CreatePopupMenu();
    for (size_t i = 0; i < g.recent.size(); i++)
        AppendMenuW(m, MF_STRING, i + 1, (shorten(g.recent[i].name, 50) + L"\t" + shorten(recentPlace(g.recent[i]), 40)).c_str());
    if (g.recent.empty()) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"沒有最近開啟的檔案");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g.recent.empty() ? MF_GRAYED : 0), 100, L"清除紀錄");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 101, L"啟動時顯示起始畫面");
    AppendMenuW(m, MF_STRING, 102, L"啟動時繼續上次開啟的檔案");
    CheckMenuRadioItem(m, 101, 102, g.resume ? 102 : 101, MF_BYCOMMAND);
    POINT p{};
    for (auto& b : g.buttons)
        if (b.id == ID_RECENT) p = {b.rc.left, b.rc.bottom};
    ClientToScreen(g.main, &p);
    int id = TrackPopupMenu(m, TPM_RETURNCMD, p.x, p.y, 0, g.main, nullptr);
    DestroyMenu(m);
    if (id == 100) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, L"Recent");
        if (!g.doc) RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, L"Session");
        g.recent.clear();
        InvalidateRect(g.view, nullptr, FALSE);
    } else if (id == 101 || id == 102) {
        setResume(id == 102);
    } else if (id > 0 && id <= (int)g.recent.size()) {
        openRecent(g.recent[id - 1]);
    }
}

// ---- 命令 ----

static void command(int id) {
    if (id >= ID_COLOR && id < ID_COLOR + kColorCount) {
        int c = id - ID_COLOR;
        if (hasSelection()) {
            g.color = c;
            highlightSelection(c);
        } else {
            g.hlMode = !(g.hlMode && g.color == c);  // 再點一次同色即關閉
            g.color = c;
        }
        refreshToolbar();
        return;
    }
    switch (id) {
    case ID_OPEN: openDialog(); break;
    case ID_DRIVE: openFromDrive(); break;
    case ID_RECENT: recentMenu(); break;
    case ID_SAVE: save(); break;
    case ID_SAVEAS: saveAs(); break;
    case ID_ZOOMOUT: zoomStep(-1, viewCenter()); break;
    case ID_ZOOMIN: zoomStep(1, viewCenter()); break;
    case ID_ZOOMTEXT: setZoom(1, false, viewCenter()); break;
    case ID_FIT: if (g.doc) setZoom(fitZoom(), true, {viewCenter().x, 0}); break;
    case ID_PAGE: {
        if (!g.doc) break;
        std::wstring prompt = L"頁碼(1 - " + std::to_wstring(g.doc->pageCount()) + L"):";
        InputArgs a{L"前往頁面", prompt.c_str(), false, {}};
        if (input(a) && _wtoi(a.value.c_str()) > 0) goToPage(_wtoi(a.value.c_str()) - 1);
        break;
    }
    case ID_HIGHLIGHT:
        if (hasSelection()) highlightSelection(g.color);
        else g.hlMode = !g.hlMode;
        refreshToolbar();
        break;
    case ID_SIDEBAR: if (g.doc) showSidebar(!g.sidebar); break;
    case ID_BOOKMARK: if (g.doc) toggleBookmark(currentPage()); break;
    case ID_UPDATE: updateApp(); break;
    case ID_COPY: copySelection(); break;
    case ID_UNDO: if (g.doc) pagesChanged(g.doc->undo()); break;
    case ID_REDO: if (g.doc) pagesChanged(g.doc->redo()); break;
    case ID_ESCAPE:
        if (hasSelection()) clearSelection();
        else g.hlMode = false;
        refreshToolbar();
        break;
    }
}

// ---- 工具列 ----

static void layoutToolbar() {
    int x = S(8), h = toolbarH();
    for (auto& b : g.buttons) {
        if (!b.id) { x += S(b.width); continue; }  // 間隔
        b.rc = {x, S(7), x + S(b.width), h - S(7)};
        x = b.rc.right + S(2);
    }
}

static bool enabled(int id) {
    if (id == ID_OPEN || id == ID_RECENT || id == ID_DRIVE || id == ID_UPDATE) return true;
    if (id == ID_SAVE) return g.doc && g.doc->dirty();
    return g.doc != nullptr;
}

static void paintToolbar(HDC dc) {
    using namespace Gdiplus;
    RECT r;
    GetClientRect(g.main, &r);
    r.bottom = toolbarH();
    fill(dc, r, RGB(250, 250, 251));
    RECT line{0, r.bottom - 1, r.right, r.bottom};
    fill(dc, line, RGB(210, 212, 217));
    Graphics gr(dc);
    gr.SetSmoothingMode(SmoothingModeAntiAlias);
    SelectObject(dc, g.font);
    SetBkMode(dc, TRANSPARENT);
    for (auto& b : g.buttons) {
        if (!b.id) continue;
        bool on = enabled(b.id), color = b.id >= ID_COLOR;
        bool active = (g.hlMode && (b.id == ID_HIGHLIGHT || b.id == ID_COLOR + g.color)) || (b.id == ID_SIDEBAR && g.sidebar) ||
                      (b.id == ID_BOOKMARK && g.doc && g.doc->bookmarkAt(currentPage()) >= 0);
        if (on && (active || g.hover == b.id)) {
            int d = S(10);
            GraphicsPath p;
            Rect q(b.rc.left, b.rc.top, b.rc.right - b.rc.left - 1, b.rc.bottom - b.rc.top - 1);
            p.AddArc(q.X, q.Y, d, d, 180, 90);
            p.AddArc(q.GetRight() - d, q.Y, d, d, 270, 90);
            p.AddArc(q.GetRight() - d, q.GetBottom() - d, d, d, 0, 90);
            p.AddArc(q.X, q.GetBottom() - d, d, d, 90, 90);
            p.CloseFigure();
            SolidBrush br(active ? Gdiplus::Color(255, 212, 226, 250) : Gdiplus::Color(255, 232, 234, 238));
            gr.FillPath(&br, &p);
        }
        if (color) {
            COLORREF c = kColors[b.id - ID_COLOR].rgb;
            int d = S(18), x = (b.rc.left + b.rc.right - d) / 2, y = (b.rc.top + b.rc.bottom - d) / 2;
            SolidBrush br(Gdiplus::Color(on ? 255 : 90, GetRValue(c), GetGValue(c), GetBValue(c)));
            gr.FillEllipse(&br, x, y, d, d);
            bool current = b.id == ID_COLOR + g.color;
            Pen pen(current && on ? Gdiplus::Color(255, 70, 80, 100) : Gdiplus::Color(50, 0, 0, 0), (REAL)S(current && on ? 2 : 1));
            gr.DrawEllipse(&pen, x, y, d, d);
            continue;
        }
        std::wstring t = b.text;
        if (b.id == ID_ZOOMTEXT) t = std::to_wstring((int)std::lround(g.zoom * 100)) + L"%";
        if (b.id == ID_PAGE) t = g.doc ? std::to_wstring(currentPage() + 1) + L" / " + std::to_wstring(g.doc->pageCount()) : L"–";
        gr.Flush(FlushIntentionSync);
        SetTextColor(dc, on ? RGB(35, 38, 45) : RGB(170, 173, 180));
        DrawTextW(dc, t.c_str(), -1, &b.rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
}

static void drawCross(Gdiplus::Graphics& gr, const RECT& r, int half, bool plus, const Gdiplus::Color& c) {
    Gdiplus::Pen pen(c, 1.3f * g.dpi / 96);
    int x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
    if (plus) {
        gr.DrawLine(&pen, x - half, y, x + half, y);
        gr.DrawLine(&pen, x, y - half, x, y + half);
    } else {
        gr.DrawLine(&pen, x - half, y - half, x + half, y + half);
        gr.DrawLine(&pen, x - half, y + half, x + half, y - half);
    }
}

static void paintTabs(HDC dc) {
    using namespace Gdiplus;
    if (!tabsH()) return;
    RECT all;
    GetClientRect(g.main, &all);
    all.top = toolbarH();
    all.bottom = headerH();
    const COLORREF idle = RGB(236, 238, 242), border = RGB(210, 212, 217);
    fill(dc, all, idle);
    fill(dc, {all.left, all.bottom - 1, all.right, all.bottom}, border);
    int n = (int)g.tabs.size();
    RECT add = tabRect(n);
    HRGN clip = CreateRectRgn(0, all.top, add.left, all.bottom);
    SelectClipRgn(dc, clip);
    for (int i = 0; i < n; i++) {
        RECT r = tabRect(i), c = closeRect(i);
        if (r.right <= 0 || r.left >= add.left) continue;
        bool active = i == g.active, hot = i == g.tabHover;
        if (active) fill(dc, r, RGB(250, 250, 251));
        else if (hot) fill(dc, {r.left, r.top, r.right, r.bottom - 1}, RGB(227, 230, 235));
        fill(dc, {r.right - 1, r.top, r.right, r.bottom}, border);
        if (active) fill(dc, {r.left, r.top, r.right - 1, r.top + S(2)}, RGB(50, 110, 220));
        bool dirty = tabAt(i).doc->dirty();
        RECT t{r.left + S(12), r.top, c.left - S(4), r.bottom};
        SelectObject(dc, g.font);
        SetTextColor(dc, active ? RGB(35, 38, 45) : RGB(95, 100, 112));
        DrawTextW(dc, tabAt(i).name.c_str(), -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        Graphics gr(dc);
        gr.SetSmoothingMode(SmoothingModeAntiAlias);
        if (hot && g.closeHover) {
            SolidBrush br(Gdiplus::Color(255, 208, 212, 220));
            gr.FillEllipse(&br, (INT)c.left, (INT)c.top, (INT)(c.right - c.left), (INT)(c.bottom - c.top));
        }
        if (dirty && !hot) {  // 未儲存的分頁以圓點表示,滑鼠移上去才換成關閉鈕
            SolidBrush br(Gdiplus::Color(255, 120, 126, 138));
            int d = S(7), x = (c.left + c.right - d) / 2, y = (c.top + c.bottom - d) / 2;
            gr.FillEllipse(&br, x, y, d, d);
        } else if (active || hot) {
            drawCross(gr, c, S(4), false, Gdiplus::Color(255, 90, 96, 108));
        }
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);
    if (g.tabHover == n) fill(dc, {add.left, add.top, add.right, add.bottom - 1}, RGB(227, 230, 235));
    Graphics gr(dc);
    drawCross(gr, add, S(5), true, Gdiplus::Color(255, 90, 96, 108));
}

static void paintHeader(HDC dc) {
    paintToolbar(dc);
    paintTabs(dc);
}

static void hoverTab(int i, bool close) {
    if (i == g.tabHover && close == g.closeHover) return;
    if (i != g.tabHover) SendMessageW(g.tip, TTM_POP, 0, 0);
    g.tabHover = i;
    g.closeHover = close;
    refreshToolbar();
}

static int buttonAt(POINT p) {
    for (auto& b : g.buttons)
        if (b.id && PtInRect(&b.rc, p) && enabled(b.id)) return b.id;
    return 0;
}

// ---- 檢視區 ----

static void dragTo(POINT pt) {
    if (g.drag == App::Text) {
        g.caret = textAt(pt);
    } else {
        POINT o = pageOrigin(g.areaPage);
        g.areaTo = {max(0L, min(pt.x - o.x, (LONG)pageW(g.areaPage))), max(0L, min(pt.y - o.y, (LONG)pageH(g.areaPage)))};
    }
    InvalidateRect(g.view, nullptr, FALSE);
}

static void contextMenu(POINT pt) {
    POINT dev;
    int p = locate(pt, dev, false);
    g.menuAnnot = -1;
    if (p >= 0) {
        double x, y;
        toPage(p, dev, x, y);
        g.menuPage = p;
        g.menuAnnot = g.doc->highlightAt(p, x, y);
    }
    if (g.menuAnnot < 0 && !hasSelection()) return;
    HMENU m = CreatePopupMenu();
    if (g.menuAnnot < 0) {
        AppendMenuW(m, MF_STRING, ID_COPY, L"複製\tCtrl+C");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    for (int i = 0; i < kColorCount; i++)
        AppendMenuW(m, MF_STRING, ID_COLOR + i, (std::wstring(g.menuAnnot < 0 ? L"標記為" : L"改成") + kColors[i].name).c_str());
    if (g.menuAnnot >= 0) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, ID_REMOVE, L"移除標記");
    }
    POINT s = pt;
    ClientToScreen(g.view, &s);
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, s.x, s.y, 0, g.main, nullptr);
    DestroyMenu(m);
    if (!id) return;
    if (g.menuAnnot < 0) {
        command(id);
        return;
    }
    if (id == ID_REMOVE) g.doc->remove(g.menuPage, g.menuAnnot);
    else g.doc->recolor(g.menuPage, g.menuAnnot, kColors[id - ID_COLOR].rgb);
    pagesChanged({g.menuPage});
}

static void onScrollBar(int bar, int code) {
    SCROLLINFO si{sizeof si, SIF_ALL};
    GetScrollInfo(g.view, bar, &si);
    int& pos = bar == SB_VERT ? g.sy : g.sx;
    switch (code) {
    case SB_LINEUP: pos -= S(48); break;
    case SB_LINEDOWN: pos += S(48); break;
    case SB_PAGEUP: pos -= (int)si.nPage * 9 / 10; break;
    case SB_PAGEDOWN: pos += (int)si.nPage * 9 / 10; break;
    case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
    case SB_TOP: pos = 0; break;
    case SB_BOTTOM: pos = si.nMax; break;
    default: return;
    }
    applyScroll();
}

static LRESULT CALLBACK viewProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static int wheelZoom = 0;
    POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        RECT r;
        GetClientRect(h, &r);
        buffered(h, r, paintView);
        return 0;
    }
    case WM_APP: InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_SIZE:
        if (g.view) layout();
        return 0;
    case WM_VSCROLL: onScrollBar(SB_VERT, LOWORD(w)); return 0;
    case WM_HSCROLL: onScrollBar(SB_HORZ, LOWORD(w)); return 0;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        int d = GET_WHEEL_DELTA_WPARAM(w);
        if (m == WM_MOUSEHWHEEL) {
            scrollBy(MulDiv(d, S(120), WHEEL_DELTA), 0);
        } else if (GET_KEYSTATE_WPARAM(w) & MK_CONTROL) {
            ScreenToClient(h, &pt);
            wheelZoom += d;
            if (std::abs(wheelZoom) >= WHEEL_DELTA) {
                zoomStep(wheelZoom, pt);
                wheelZoom = 0;
            }
        } else if (GET_KEYSTATE_WPARAM(w) & MK_SHIFT) {
            scrollBy(-MulDiv(d, S(120), WHEEL_DELTA), 0);
        } else {
            scrollBy(0, -MulDiv(d, S(120), WHEEL_DELTA));
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(g.main);
        g.recentPressed = recentAt(pt);
        if (!g.doc) return 0;
        POINT dev;
        int p = locate(pt, dev, true);
        if (g.hlMode && g.doc->chars(p).empty()) {  // 掃描頁沒有文字可選,改用框選標記
            clearSelection();
            g.drag = App::Area;
            g.areaPage = p;
            g.areaFrom = g.areaTo = dev;
        } else {
            TextPos t = textAt(pt);
            if (!(w & MK_SHIFT) || g.anchor.page < 0) g.anchor = t;
            g.caret = t;
            g.drag = App::Text;
        }
        SetCapture(h);
        SetTimer(h, 1, 30, nullptr);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        if (g.doc) {
            POINT dev;
            double x, y;
            int p = locate(pt, dev, true);
            toPage(p, dev, x, y);
            if (!g.doc->overText(p, x, y)) return 0;
            g.doc->wordAt(g.doc->nearest(p, x, y), g.anchor, g.caret);
            if (g.hlMode) highlightSelection(g.color);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (g.drag) dragTo(pt);
        if (!g.doc) {
            if (int i = recentAt(pt); i != g.recentHover) {
                g.recentHover = i;
                InvalidateRect(h, nullptr, FALSE);
            }
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
        }
        return 0;
    case WM_MOUSELEAVE:
        g.recentHover = -1;
        if (!g.doc) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_TIMER: {  // 拖曳到視窗外時自動捲動
        if (!g.drag) return 0;
        GetCursorPos(&pt);
        ScreenToClient(h, &pt);
        SIZE v = viewSize();
        int dy = pt.y < 0 ? pt.y : pt.y > v.cy ? pt.y - v.cy : 0;
        if (dy) {
            scrollBy(0, max(-S(60), min(S(60), dy / 2 + (dy > 0 ? 1 : -1))));
            dragTo(pt);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (int i = recentAt(pt); i >= 0 && i == g.recentPressed) {
            g.recentPressed = -1;
            if (i == kResumeRow) setResume(!g.resume);
            else openRecent(Recent(g.recent[i]));
            return 0;
        }
        if (g.drag) {
            dragTo(pt);
            auto mode = g.drag;
            ReleaseCapture();
            if (mode == App::Area) highlightArea();
            else if (g.hlMode) highlightSelection(g.color);
            else InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        g.drag = App::None;
        KillTimer(h, 1);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_RBUTTONUP:
        if (g.doc && !g.drag) contextMenu(pt);
        if (int i = recentAt(pt); i >= 0 && i != kResumeRow) {
            Recent r = g.recent[i];
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 1, L"從紀錄中移除");
            ClientToScreen(h, &pt);
            if (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g.main, nullptr) == 1) updateRecent(r, false);
            DestroyMenu(menu);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            bool beam = g.doc && g.hlMode;
            if (g.doc && !beam) {
                POINT dev;
                GetCursorPos(&pt);
                ScreenToClient(h, &pt);
                int p = locate(pt, dev, false);
                double x, y;
                if (p >= 0) {
                    toPage(p, dev, x, y);
                    beam = g.doc->overText(p, x, y);
                }
            }
            bool hand = false;
            if (!g.doc) {
                GetCursorPos(&pt);
                ScreenToClient(h, &pt);
                hand = recentAt(pt) >= 0;
            }
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : beam ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- 主視窗 ----

static bool onKey(WPARAM k) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    int page = viewSize().cy * 9 / 10;
    if (ctrl) {
        switch (k) {
        case 'O': command(ID_OPEN); return true;
        case 'D': command(ID_DRIVE); return true;
        case 'R': command(ID_RECENT); return true;
        case 'S': command(shift ? ID_SAVEAS : ID_SAVE); return true;
        case 'C': command(ID_COPY); return true;
        case 'Z': command(shift ? ID_REDO : ID_UNDO); return true;
        case 'Y': command(ID_REDO); return true;
        case 'H': command(ID_HIGHLIGHT); return true;
        case 'G': command(ID_PAGE); return true;
        case 'B': command(ID_BOOKMARK); return true;
        case 'T': command(ID_SIDEBAR); return true;
        case 'W': closeTab(g.active); return true;
        case VK_TAB: case VK_NEXT: case VK_PRIOR:
            if (int n = (int)g.tabs.size()) activateTab((g.active + (k == VK_PRIOR || (k == VK_TAB && shift) ? n - 1 : 1)) % n);
            return true;
        case '0': command(ID_FIT); return true;
        case '1': command(ID_ZOOMTEXT); return true;
        case VK_OEM_PLUS: case VK_ADD: command(ID_ZOOMIN); return true;
        case VK_OEM_MINUS: case VK_SUBTRACT: command(ID_ZOOMOUT); return true;
        case VK_HOME: goToPage(0); return true;
        case VK_END: scrollBy(0, g.contentH); return true;
        }
        return false;
    }
    switch (k) {
    case VK_UP: scrollBy(0, -S(48)); return true;
    case VK_DOWN: scrollBy(0, S(48)); return true;
    case VK_LEFT: shift ? scrollBy(-S(48), 0) : turnPage(-1); return true;
    case VK_RIGHT: shift ? scrollBy(S(48), 0) : turnPage(1); return true;
    case VK_SPACE: scrollBy(0, shift ? -page : page); return true;
    case VK_PRIOR: scrollBy(0, -page); return true;
    case VK_NEXT: scrollBy(0, page); return true;
    case VK_HOME: goToPage(0); return true;
    case VK_END: scrollBy(0, g.contentH); return true;
    case VK_ESCAPE: command(ID_ESCAPE); return true;
    }
    return false;
}

static void setDpi(int dpi) {
    g.dpi = dpi;
    NONCLIENTMETRICSW nm{sizeof nm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0, dpi);
    if (g.font) DeleteObject(g.font);
    g.font = CreateFontIndirectW(&nm.lfMessageFont);
    nm.lfMessageFont.lfWeight = FW_SEMIBOLD;
    if (g.bold) DeleteObject(g.bold);
    g.bold = CreateFontIndirectW(&nm.lfMessageFont);
    styleTree();
    layoutToolbar();
    dropTiles();
}

constexpr ULONG_PTR kOpenMessage = 0x50444631;

// 已有視窗時請它以新分頁開啟;對方沒有接受時回傳 false
static bool sendToWindow(const std::vector<std::wstring>& files) {
    HWND h = FindWindowW(L"PDFReaderMain", nullptr);
    if (!h) return false;
    std::wstring all;
    for (auto& f : files) all += f + L"\n";
    COPYDATASTRUCT c{kOpenMessage, (DWORD)(all.size() * sizeof(wchar_t)), (void*)all.data()};
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    AllowSetForegroundWindow(pid);
    DWORD_PTR ok = 0;
    return SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 10000, &ok) && ok == TRUE;
}

static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        g.main = h;
        setDpi(GetDpiForWindow(h));
        DragAcceptFiles(h, TRUE);
        g.view = CreateWindowExW(0, L"PDFReaderView", nullptr, WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL, 0, 0, 0, 0, h,
                                 nullptr, g.inst, nullptr);
        g.tree = CreateWindowExW(0, WC_TREEVIEWW, nullptr, WS_CHILD | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS |
                                 TVS_FULLROWSELECT | TVS_INFOTIP | TVS_TRACKSELECT | TVS_NOHSCROLL, 0, 0, 0, 0, h, nullptr, g.inst, nullptr);
        SetWindowTheme(g.tree, L"Explorer", nullptr);
        TreeView_SetExtendedStyle(g.tree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
        TreeView_SetBkColor(g.tree, kSideColor);
        styleTree();
        g.tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0, 0, 0, 0, h, nullptr, g.inst, nullptr);
        return 0;
    case WM_SIZE:
        if (w == SIZE_MINIMIZED) return 0;
        relayout();
        if (g.doc) showActiveTab();
        if (g.tip) {  // 提示範圍涵蓋整列分頁,內容依滑鼠位置決定
            TOOLINFOW t{sizeof t, TTF_SUBCLASS, h, 1, {0, toolbarH(), LOWORD(l), toolbarH() + S(34)}, nullptr, LPSTR_TEXTCALLBACKW, 0, nullptr};
            SendMessageW(g.tip, TTM_DELTOOLW, 0, (LPARAM)&t);
            SendMessageW(g.tip, TTM_ADDTOOLW, 0, (LPARAM)&t);
        }
        return 0;
    case WM_DPICHANGED: {
        setDpi(HIWORD(w));
        auto* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_GETMINMAXINFO:
        if (g.main)  // 視窗太窄時,最右邊的「檢查更新」可以被遮住
            ((MINMAXINFO*)l)->ptMinTrackSize = {g.buttons[g.buttons.size() - 3].rc.right + S(26), S(320)};
        return 0;
    case WM_ERASEBKGND:
        if (int side = sidebarW()) {
            RECT strip{side - splitterW(), headerH(), side, 32767};
            fill((HDC)w, strip, RGB(210, 212, 217));
        }
        return 1;
    case WM_NOTIFY: {
        auto* n = (NMHDR*)l;
        if (n->hwndFrom == g.tip && n->code == TTN_GETDISPINFOW) {
            static std::wstring text;
            text = g.tabHover < 0 || !tabsH() || GetCapture() == h ? L"" : g.tabHover == (int)g.tabs.size() ? L"開啟檔案" : tabAt(g.tabHover).name;
            ((NMTTDISPINFOW*)l)->lpszText = (LPWSTR)text.c_str();
            return 0;
        }
        if (n->hwndFrom != g.tree || !g.doc) break;
        if (n->code == NM_CUSTOMDRAW) {
            auto* cd = (NMTVCUSTOMDRAW*)l;
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
            drawNode(*cd);
            return CDRF_SKIPDEFAULT;
        }
        if (n->code == TVN_GETINFOTIPW) {  // 標題被省略時可看到全文
            auto* t = (NMTVGETINFOTIPW*)l;
            if (t->lParam != kNoTarget) lstrcpynW(t->pszText, nodeText(t->hItem).c_str(), t->cchTextMax);
            return 0;
        }
        if (n->code == TVN_ITEMEXPANDEDW) {
            markCurrentChapter();
            return 0;
        }
        if (n->code == TVN_SELCHANGEDW) {
            auto* t = (NMTREEVIEWW*)l;
            if (t->action == TVC_BYMOUSE || t->action == TVC_BYKEYBOARD) followNode(t->itemNew.hItem);
        }
        if (n->code == NM_CLICK) {  // 再點一次已選取的項目也要跳轉
            TVHITTESTINFO ht{};
            GetCursorPos(&ht.pt);
            ScreenToClient(g.tree, &ht.pt);
            HTREEITEM hit = TreeView_HitTest(g.tree, &ht);
            if (hit && !(ht.flags & TVHT_ONITEMBUTTON)) {
                if (!TreeView_GetParent(g.tree, hit)) TreeView_Expand(g.tree, hit, TVE_TOGGLE);  // 點區段標題可收合
                else if (hit == TreeView_GetSelection(g.tree)) followNode(hit);
            }
        }
        if (n->code == NM_RCLICK) {
            POINT p;
            GetCursorPos(&p);
            treeMenu(p);
            return 1;
        }
        break;
    }
    case WM_SETCURSOR: {
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(h, &p);
        if ((HWND)w == h && LOWORD(l) == HTCLIENT && p.y >= headerH()) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
            return TRUE;
        }
        break;
    }
    case WM_CAPTURECHANGED:
        g.resizing = false;
        g.tabPressed = -1;
        return 0;
    case WM_PAINT: {
        RECT r;
        GetClientRect(h, &r);
        r.bottom = headerH();
        buffered(h, r, paintHeader);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g.resizing) {
            g.sideWidth = max(120, MulDiv(GET_X_LPARAM(l), 96, g.dpi));
            layoutChildren();
            return 0;
        }
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (g.tabPressed >= 0 && !g.closePressed) {  // 拖曳調整分頁順序
            moveTab(max(0, min((int)(pt.x + g.tabScroll) / tabW(), (int)g.tabs.size() - 1)));
            return 0;
        }
        bool close;
        int tab = tabHit(pt, close);
        hoverTab(tab, close);
        int b = buttonAt(pt);
        if (b != g.hover) {
            g.hover = b;
            refreshToolbar();
        }
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        g.hover = 0;
        g.tabHover = -1;
        refreshToolbar();
        return 0;
    case WM_LBUTTONDOWN: {
        if (GET_Y_LPARAM(l) >= headerH()) {  // 拖曳側邊欄的分隔線
            g.resizing = true;
            SetCapture(h);
            return 0;
        }
        bool close;
        int tab = tabHit({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, close);
        if (tab == (int)g.tabs.size()) {
            command(ID_OPEN);
            return 0;
        }
        if (tab >= 0) {
            SetFocus(h);
            if (!close) activateTab(tab);
            SetCapture(h);
            g.tabPressed = tab;
            g.closePressed = close;
            return 0;
        }
        g.pressed = buttonAt({GET_X_LPARAM(l), GET_Y_LPARAM(l)});
        return 0;
    }
    case WM_MBUTTONUP: {
        bool close;
        int tab = tabHit({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, close);
        if (tab >= 0 && tab < (int)g.tabs.size() && !GetCapture()) closeTab(tab);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g.resizing) {
            ReleaseCapture();
            relayout();
            return 0;
        }
        if (g.tabPressed >= 0) {
            int was = g.tabPressed;
            bool close, wasClose = g.closePressed;
            ReleaseCapture();
            int tab = tabHit({GET_X_LPARAM(l), GET_Y_LPARAM(l)}, close);
            if (wasClose && close && tab == was) closeTab(tab);
            return 0;
        }
        int b = buttonAt({GET_X_LPARAM(l), GET_Y_LPARAM(l)}), was = g.pressed;
        g.pressed = 0;
        if (b && b == was) command(b);
        return 0;
    }
    case WM_KEYDOWN:
        if (!g.drag && g.tabPressed < 0 && onKey(w)) return 0;
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &p);
        if (p.y < toolbarH() || p.y >= headerH()) return SendMessageW(g.view, m, w, l);
        scrollTabs(g.tabScroll + MulDiv(m == WM_MOUSEWHEEL ? -GET_WHEEL_DELTA_WPARAM(w) : GET_WHEEL_DELTA_WPARAM(w), S(90), WHEEL_DELTA));
        refreshToolbar();
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t f[32768];
        for (UINT i = 0, n = DragQueryFileW((HDROP)w, 0xFFFFFFFF, nullptr, 0); i < n; i++)
            if (DragQueryFileW((HDROP)w, i, f, 32768)) g.incoming.push_back(f);
        DragFinish((HDROP)w);
        SetForegroundWindow(h);
        openIncoming();
        return 0;
    }
    case WM_COPYDATA: {  // 另一個程序要求在這個視窗開啟檔案
        auto* c = (COPYDATASTRUCT*)l;
        if (c->dwData != kOpenMessage || !c->cbData || c->cbData % sizeof(wchar_t)) return FALSE;
        std::wstring all((const wchar_t*)c->lpData, c->cbData / sizeof(wchar_t));
        for (auto& f : splitLines(all)) g.incoming.push_back(f);
        if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
        SetForegroundWindow(GetLastActivePopup(h));  // 有對話框時焦點要留在對話框
        SetTimer(h, 2, USER_TIMER_MINIMUM, nullptr);  // 先回覆對方,再開啟
        return TRUE;
    }
    case WM_TIMER:
        if (w == 2) openIncoming();
        return 0;
    case WM_CLOSE:
        if (confirmAll()) DestroyWindow(h);
        return 0;
    case WM_QUERYENDSESSION: return confirmAll();
    case WM_ENDSESSION:
        if (w) saveSession();
        if (w) savePosition();  // 關機或登出時不會收到 WM_DESTROY
        return 0;
    case WM_DESTROY:
        savePosition();
        saveSession();
        g.tabs.clear();
        g.doc.reset();  // 需在 PDFium 結束前釋放
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    std::vector<std::wstring> files;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; i++) files.push_back(fullPath(argv[i]));  // 相對路徑對另一個程序沒有意義
        LocalFree(argv);
    }
    // 在檔案總管一次開啟多個檔案時會同時啟動多個程序,依序處理才會集中到同一個視窗
    HANDLE turn = CreateMutexW(nullptr, FALSE, L"Local\\PDFReader.Start");
    if (turn) WaitForSingleObject(turn, 15000);
    if (!files.empty() && sendToWindow(files)) return 0;

    g.inst = inst;
    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    Gdiplus::GdiplusStartupInput gi;
    ULONG_PTR gt;
    Gdiplus::GdiplusStartup(&gt, &gi, nullptr);
    FPDF_InitLibrary();

    g.buttons = {{ID_SIDEBAR, L"目錄", 48, {}}, {ID_OPEN, L"開啟", 48, {}}, {ID_RECENT, L"最近", 48, {}}, {ID_DRIVE, L"Google 雲端", 90, {}}, {ID_SAVE, L"儲存", 48, {}},
                 {0, L"", 8, {}}, {ID_ZOOMOUT, L"−", 28, {}}, {ID_ZOOMTEXT, L"", 52, {}}, {ID_ZOOMIN, L"+", 28, {}},
                 {ID_FIT, L"符合寬度", 72, {}}, {ID_PAGE, L"", 80, {}}, {0, L"", 8, {}}, {ID_BOOKMARK, L"書籤", 48, {}},
                 {ID_HIGHLIGHT, L"螢光筆", 60, {}}};
    for (int i = 0; i < kColorCount; i++) g.buttons.push_back({ID_COLOR + i, L"", 28, {}});
    g.buttons.push_back({0, L"", 8, {}});
    g.buttons.push_back({ID_UPDATE, L"檢查更新", 76, {}});

    WNDCLASSEXW c{sizeof c};
    c.hInstance = inst;
    c.lpfnWndProc = mainProc;
    c.lpszClassName = L"PDFReaderMain";
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    c.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&c);
    c.lpfnWndProc = viewProc;
    c.lpszClassName = L"PDFReaderView";
    c.style = CS_DBLCLKS;
    c.hCursor = nullptr;
    RegisterClassExW(&c);

    const wchar_t* key = L"Software\\PDFReader";
    DWORD side = 0, sz = sizeof side;
    RegGetValueW(HKEY_CURRENT_USER, key, L"Sidebar", RRF_RT_REG_DWORD, nullptr, &side, &sz);
    g.sidebar = side != 0;
    DWORD resume = 0;
    sz = sizeof resume;
    RegGetValueW(HKEY_CURRENT_USER, key, L"Resume", RRF_RT_REG_DWORD, nullptr, &resume, &sz);
    g.resume = resume != 0;
    bool alone = !FindWindowW(L"PDFReaderMain", nullptr);  // 已有其他視窗時不還原,避免同一份檔案開兩次
    loadRecent();

    int dpi = GetDpiForSystem();
    HWND h = CreateWindowExW(0, L"PDFReaderMain", kTitle, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             MulDiv(980, dpi, 96), MulDiv(860, dpi, 96), nullptr, nullptr, inst, nullptr);
    ShowWindow(h, show);

    if (turn) {
        ReleaseMutex(turn);
        CloseHandle(turn);
    }
    cleanUpdateFiles();
    bool reopened = files.empty();
    if (reopened) files = loadLines(L"Reopen");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"Reopen");
    if (files.empty() && g.resume && alone) {
        restoreSession();
    } else {
        g.restoring = reopened;
        openFiles(files);
        g.restoring = false;
        saveSession();
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // 焦點在側邊欄時,Ctrl 快速鍵與 Esc 仍由主視窗處理
        if (msg.message == WM_KEYDOWN && msg.hwnd == g.tree) {
            if (msg.wParam == VK_ESCAPE) {
                SetFocus(g.main);
                continue;
            }
            bool page = msg.wParam == VK_LEFT || msg.wParam == VK_RIGHT;  // 點過目錄後仍可用左右鍵換頁
            if ((page || GetKeyState(VK_CONTROL) < 0) && onKey(msg.wParam)) continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    dropTiles();
    FPDF_DestroyLibrary();
    Gdiplus::GdiplusShutdown(gt);
    return (int)msg.wParam;
}
