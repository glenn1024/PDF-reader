#include "pdf.h"
#include <algorithm>
#include <cmath>
#include <fpdf_signature.h>

static int readBlock(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
    OVERLAPPED ov{};
    ov.Offset = pos;
    DWORD got = 0;
    return ReadFile((HANDLE)param, buf, size, &got, &ov) && got == size;
}

std::wstring tempPdfPath() {
    static unsigned n = 0;
    wchar_t dir[MAX_PATH + 1];
    GetTempPathW(MAX_PATH + 1, dir);
    return std::wstring(dir) + L"PDFReader-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
           std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++n) + L".pdf";
}

PdfDoc::~PdfDoc() {
    close();
    if (temporary_) DeleteFileW(backing_.c_str());
}

void PdfDoc::unload(Page& p) {
    if (p.text) FPDFText_ClosePage(p.text);
    if (p.page) FPDF_ClosePage(p.page);
    p = {};
}

void PdfDoc::close() {
    for (auto& kv : pages_) unload(kv.second);
    pages_.clear();
    if (doc_) FPDF_CloseDocument(doc_);
    doc_ = nullptr;
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
    undo_.clear();
    redo_.clear();
    touched_.clear();
    sizes_.clear();
}

unsigned long PdfDoc::open(const std::wstring& path, const std::string& password, bool temporary) {
    close();
    forceDirty_ = false;
    file_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER len{};
    if (file_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(file_, &len) || len.HighPart) {
        close();
        return FPDF_ERR_FILE;
    }
    access_ = {len.LowPart, readBlock, file_};
    doc_ = FPDF_LoadCustomDocument(&access_, password.c_str());
    if (!doc_) {
        unsigned long e = FPDF_GetLastError();
        close();
        return e ? e : FPDF_ERR_UNKNOWN;
    }
    int n = FPDF_GetPageCount(doc_);
    sizes_.resize(n > 0 ? n : 0);
    for (int i = 0; i < n; i++)
        if (!FPDF_GetPageSizeByIndexF(doc_, i, &sizes_[i]) || sizes_[i].width < 1 || sizes_[i].height < 1)
            sizes_[i] = {612, 792};
    if (sizes_.empty()) {
        close();
        return FPDF_ERR_FORMAT;
    }
    backing_ = path;
    password_ = password;
    temporary_ = temporary;
    readOutline();
    return FPDF_ERR_SUCCESS;
}

// ---- 目錄與書籤 ----

void PdfDoc::readOutline() {
    outline_.clear();
    bookmarks_.clear();
    groupIndex_ = -1;
    std::set<FPDF_BOOKMARK> seen;  // 損壞的檔案可能有循環參照
    struct Frame { FPDF_BOOKMARK item; int depth; };
    std::vector<Frame> stack;
    if (FPDF_BOOKMARK first = FPDFBookmark_GetFirstChild(doc_, nullptr)) stack.push_back({first, 0});
    int topIndex = 0;
    bool inGroup = false;
    while (!stack.empty() && seen.size() < 50000) {
        Frame f = stack.back();
        stack.pop_back();
        if (!seen.insert(f.item).second) continue;
        std::vector<unsigned short> buf(FPDFBookmark_GetTitle(f.item, nullptr, 0) / 2 + 1);
        FPDFBookmark_GetTitle(f.item, buf.data(), (unsigned long)buf.size() * 2);
        std::wstring title((const wchar_t*)buf.data());
        for (auto& c : title)
            if (c < 32) c = L' ';

        FPDF_DEST dest = FPDFBookmark_GetDest(doc_, f.item);
        if (!dest) {
            FPDF_ACTION act = FPDFBookmark_GetAction(f.item);
            if (act && FPDFAction_GetType(act) == PDFACTION_GOTO) dest = FPDFAction_GetDest(doc_, act);
        }
        int page = dest ? FPDFDest_GetDestPageIndex(doc_, dest) : -1;
        if (page >= pageCount()) page = -1;
        FPDF_BOOL hasX = 0, hasY = 0, hasZoom = 0;
        float x = 0, y = 0, zoom = 0;
        if (page >= 0) FPDFDest_GetLocationInPage(dest, &hasX, &hasY, &hasZoom, &x, &y, &zoom);

        if (f.depth == 0) {
            inGroup = groupIndex_ < 0 && title == kBookmarkGroup;
            if (inGroup) groupIndex_ = topIndex;
            topIndex++;
        }
        if (!inGroup) outline_.push_back({title, f.depth, page, hasX ? x : NAN, hasY ? y : NAN, FPDFBookmark_GetCount(f.item) > 0});
        else if (f.depth == 1 && page >= 0 && bookmarkAt(page) < 0) bookmarks_.push_back({page, title});

        if (FPDF_BOOKMARK next = FPDFBookmark_GetNextSibling(doc_, f.item)) stack.push_back({next, f.depth});
        if (FPDF_BOOKMARK child = FPDFBookmark_GetFirstChild(doc_, f.item))
            if (f.depth < 32) stack.push_back({child, f.depth + 1});
    }
    std::sort(bookmarks_.begin(), bookmarks_.end(), [](auto& a, auto& b) { return a.page < b.page; });
    savedBookmarks_ = bookmarks_;
}

int PdfDoc::bookmarkAt(int page) const {
    for (size_t i = 0; i < bookmarks_.size(); i++)
        if (bookmarks_[i].page == page) return (int)i;
    return -1;
}

void PdfDoc::toggleBookmark(int page) {
    int i = bookmarkAt(page);
    if (i >= 0) {
        bookmarks_.erase(bookmarks_.begin() + i);
        return;
    }
    auto at = std::find_if(bookmarks_.begin(), bookmarks_.end(), [&](auto& b) { return b.page > page; });
    bookmarks_.insert(at, {page, L"第 " + std::to_wstring(page + 1) + L" 頁"});
}

PdfDoc::Page& PdfDoc::load(int i) {
    auto it = pages_.find(i);
    if (it == pages_.end()) {
        while (pages_.size() >= 8) {  // 只保留最近用到的幾頁
            auto old = std::min_element(pages_.begin(), pages_.end(),
                                        [](auto& a, auto& b) { return a.second.used < b.second.used; });
            unload(old->second);
            pages_.erase(old);
        }
        it = pages_.emplace(i, Page{}).first;
        it->second.page = FPDF_LoadPage(doc_, i);
    }
    it->second.used = ++tick_;
    return it->second;
}

const std::vector<CharInfo>& PdfDoc::chars(int i) {
    Page& p = load(i);
    if (p.charsReady) return p.chars;
    p.charsReady = true;
    if (p.page) p.text = FPDFText_LoadPage(p.page);
    int n = p.text ? FPDFText_CountChars(p.text) : 0;
    for (int c = 0; c < n; c++) {
        CharInfo ci{};
        ci.ch = FPDFText_GetUnicode(p.text, c);
        ci.dx = 1;
        double l = 0, r = 0, b = 0, t = 0;
        FPDFText_GetCharBox(p.text, c, &l, &r, &b, &t);
        FS_RECTF box{};
        // 寬鬆外框含字型的上下緣,同一行高度一致,看起來才像螢光筆
        if (!FPDFText_GetLooseCharBox(p.text, c, &box) || std::fabs(box.top - box.bottom) < 0.5f)
            box = {(float)l, (float)t, (float)r, (float)b};
        if (box.left > box.right) std::swap(box.left, box.right);
        if (box.bottom > box.top) std::swap(box.bottom, box.top);
        ci.box = box;
        bool space = ci.ch <= 32 || ci.ch == 0xA0 || ci.ch == 0x3000;
        ci.visible = !space && FPDFText_IsGenerated(p.text, c) != 1 && box.right > box.left && box.top > box.bottom;
        float a = FPDFText_GetCharAngle(p.text, c);
        if (a >= 0) {
            ci.dx = std::cos(a);
            ci.dy = -std::sin(a);
        }
        p.chars.push_back(ci);
    }
    return p.chars;
}

TextPos PdfDoc::nearest(int page, double x, double y) {
    auto& cs = chars(page);
    double best = 1e30;
    TextPos r{page, 0};
    for (int i = 0; i < (int)cs.size(); i++) {
        auto& c = cs[i];
        if (!c.visible) continue;
        double ex = std::max({c.box.left - x, x - c.box.right, 0.0});
        double ey = std::max({c.box.bottom - y, y - c.box.top, 0.0});
        // 跨行距離的權重高於行內距離,拖過行尾時才會留在同一行
        double d = std::fabs(c.dx) > 0.7f ? ex + ey * 10 : ex * 10 + ey;
        if (d >= best) continue;
        best = d;
        double mx = (c.box.left + c.box.right) / 2, my = (c.box.top + c.box.bottom) / 2;
        r.idx = i + ((x - mx) * c.dx + (y - my) * c.dy > 0 ? 1 : 0);
    }
    return r;
}

bool PdfDoc::overText(int page, double x, double y) {
    for (auto& c : chars(page))
        if (c.visible && x >= c.box.left - 2 && x <= c.box.right + 2 && y >= c.box.bottom && y <= c.box.top) return true;
    return false;
}

void PdfDoc::wordAt(TextPos p, TextPos& a, TextPos& b) {
    auto& cs = chars(p.page);
    auto word = [&](int i) { return i >= 0 && i < (int)cs.size() && cs[i].ch < 0x10000 && iswalnum((wint_t)cs[i].ch); };
    a = b = p;
    while (word(a.idx - 1)) a.idx--;
    while (word(b.idx)) b.idx++;
}

std::vector<FS_RECTF> PdfDoc::lineRects(int page, int from, int to) {
    std::vector<FS_RECTF> out;
    auto& cs = chars(page);
    bool lastV = false;
    for (int i = std::max(from, 0); i < to && i < (int)cs.size(); i++) {
        if (!cs[i].visible) continue;
        FS_RECTF b = cs[i].box;
        bool v = std::fabs(cs[i].dx) <= 0.7f;
        if (!out.empty() && v == lastV) {
            FS_RECTF& c = out.back();
            // cross = 垂直於書寫方向的重疊量;gap = 沿書寫方向的間距
            float ox = std::min(b.right, c.right) - std::max(b.left, c.left);
            float oy = std::min(b.top, c.top) - std::max(b.bottom, c.bottom);
            float cross = v ? ox : oy, gap = v ? -oy : -ox;
            float hb = v ? b.right - b.left : b.top - b.bottom, hc = v ? c.right - c.left : c.top - c.bottom;
            if (cross > 0.5f * std::min(hb, hc) && gap < 2 * std::max(hb, hc)) {
                c = {std::min(c.left, b.left), std::max(c.top, b.top), std::max(c.right, b.right), std::min(c.bottom, b.bottom)};
                continue;
            }
        }
        out.push_back(b);
        lastV = v;
    }
    return out;
}

std::wstring PdfDoc::text(TextPos a, TextPos b) {
    std::wstring s;
    for (int p = a.page; p <= b.page; p++) {
        auto& cs = chars(p);
        int from = p == a.page ? a.idx : 0, to = p == b.page ? b.idx : (int)cs.size();
        for (int i = from; i < to && i < (int)cs.size(); i++) {
            unsigned c = cs[i].ch;
            if (c == 2 || c == 0xFFFE) c = '-';  // PDFium 對行尾連字號的內部代碼
            if (!c) continue;
            if (c >= 0x10000) {
                s += (wchar_t)(0xD800 + ((c - 0x10000) >> 10));
                s += (wchar_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
            } else {
                s += (wchar_t)c;
            }
        }
        if (p < b.page) s += L"\r\n";
    }
    return s;
}

// ---- 螢光筆註解 ----

static std::vector<FS_QUADPOINTSF> quads(FPDF_ANNOTATION a) {
    std::vector<FS_QUADPOINTSF> v(FPDFAnnot_CountAttachmentPoints(a));
    for (size_t i = 0; i < v.size(); i++) FPDFAnnot_GetAttachmentPoints(a, i, &v[i]);
    return v;
}

// 有外觀串流時 PDFium 不允許讀寫顏色,所以先清掉外觀,由 PDFium 依顏色重新產生。
static COLORREF takeColor(FPDF_ANNOTATION a) {
    unsigned r = 255, g = 230, b = 0, al = 255;
    FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr);
    FPDFAnnot_GetColor(a, FPDFANNOT_COLORTYPE_Color, &r, &g, &b, &al);
    return RGB(r, g, b);
}

// 不自行寫入外觀串流:FPDFAnnot_SetAP 無法指定 Multiply 混色,會把文字蓋住。
// 只存標準的 /C 與 /QuadPoints,由各閱讀器(包括 PDFium)以正確的螢光筆效果繪製。
static void setColor(FPDF_ANNOTATION a, COLORREF c) {
    FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr);
    FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, GetRValue(c), GetGValue(c), GetBValue(c), 255);
}

static void setHidden(FPDF_ANNOTATION a, bool hidden) {
    int f = FPDFAnnot_GetFlags(a);
    FPDFAnnot_SetFlags(a, hidden ? f | FPDF_ANNOT_FLAG_HIDDEN : f & ~FPDF_ANNOT_FLAG_HIDDEN);
}

void PdfDoc::push(Group g) {
    for (auto& e : g) touched_.insert({e.page, e.index});
    undo_.push_back(std::move(g));
    redo_.clear();
}

bool PdfDoc::addHighlights(const std::vector<NewHighlight>& items, COLORREF color) {
    Group g;
    for (auto& it : items) {
        FPDF_PAGE pg = page(it.page);
        if (!pg || it.rects.empty()) continue;
        FPDF_ANNOTATION a = FPDFPage_CreateAnnot(pg, FPDF_ANNOT_HIGHLIGHT);
        if (!a) continue;
        FS_RECTF u = it.rects[0];
        for (auto& r : it.rects) {
            FS_QUADPOINTSF q{r.left, r.top, r.right, r.top, r.left, r.bottom, r.right, r.bottom};
            FPDFAnnot_AppendAttachmentPoints(a, &q);
            u = {std::min(u.left, r.left), std::max(u.top, r.top), std::max(u.right, r.right), std::min(u.bottom, r.bottom)};
        }
        FPDFAnnot_SetRect(a, &u);
        FPDFAnnot_SetFlags(a, FPDF_ANNOT_FLAG_PRINT);
        setColor(a, color);
        g.push_back({it.page, FPDFPage_GetAnnotIndex(pg, a), true, false, false, 0, 0});
        FPDFPage_CloseAnnot(a);
    }
    if (g.empty()) return false;
    push(std::move(g));
    return true;
}

int PdfDoc::highlightAt(int pageIndex, double x, double y) {
    FPDF_PAGE pg = page(pageIndex);
    for (int i = pg ? FPDFPage_GetAnnotCount(pg) - 1 : -1; i >= 0; i--) {  // 由上層往下找
        FPDF_ANNOTATION a = FPDFPage_GetAnnot(pg, i);
        if (!a) continue;
        bool hit = false;
        if (FPDFAnnot_GetSubtype(a) == FPDF_ANNOT_HIGHLIGHT && !(FPDFAnnot_GetFlags(a) & FPDF_ANNOT_FLAG_HIDDEN))
            for (auto& q : quads(a))
                hit |= x >= std::min({q.x1, q.x2, q.x3, q.x4}) && x <= std::max({q.x1, q.x2, q.x3, q.x4}) &&
                       y >= std::min({q.y1, q.y2, q.y3, q.y4}) && y <= std::max({q.y1, q.y2, q.y3, q.y4});
        FPDFPage_CloseAnnot(a);
        if (hit) return i;
    }
    return -1;
}

void PdfDoc::recolor(int p, int index, COLORREF color) {
    FPDF_ANNOTATION a = FPDFPage_GetAnnot(page(p), index);
    if (!a) return;
    COLORREF old = takeColor(a);
    setColor(a, color);
    FPDFPage_CloseAnnot(a);
    push({{p, index, false, false, true, old, color}});
}

void PdfDoc::remove(int p, int index) {
    Edit e{p, index, false, true, false, 0, 0};
    apply(e, false);
    push({e});
}

void PdfDoc::apply(const Edit& e, bool back) {
    FPDF_ANNOTATION a = FPDFPage_GetAnnot(page(e.page), e.index);
    if (!a) return;
    setHidden(a, back ? e.hiddenBefore : e.hiddenAfter);
    if (e.recolored) setColor(a, back ? e.colorBefore : e.colorAfter);
    FPDFPage_CloseAnnot(a);
}

std::vector<int> PdfDoc::step(std::vector<Group>& from, std::vector<Group>& to, bool back) {
    std::vector<int> pagesChanged;
    if (from.empty()) return pagesChanged;
    for (auto& e : from.back()) {
        apply(e, back);
        pagesChanged.push_back(e.page);
    }
    to.push_back(std::move(from.back()));
    from.pop_back();
    return pagesChanged;
}

std::vector<int> PdfDoc::undo() { return step(undo_, redo_, true); }
std::vector<int> PdfDoc::redo() { return step(redo_, undo_, false); }

// ---- 存檔 ----

// 真正移除使用者刪掉的註解(連同附屬的彈出視窗)
void PdfDoc::purgeHidden() {
    std::map<int, std::set<int>> gone;
    for (auto& t : touched_) {
        FPDF_PAGE pg = page(t.first);
        FPDF_ANNOTATION a = FPDFPage_GetAnnot(pg, t.second);
        if (!a) continue;
        if (FPDFAnnot_GetFlags(a) & FPDF_ANNOT_FLAG_HIDDEN) {
            gone[t.first].insert(t.second);
            if (FPDF_ANNOTATION pop = FPDFAnnot_GetLinkedAnnot(a, "Popup")) {
                int i = FPDFPage_GetAnnotIndex(pg, pop);
                if (i >= 0) gone[t.first].insert(i);
                FPDFPage_CloseAnnot(pop);
            }
        }
        FPDFPage_CloseAnnot(a);
    }
    for (auto& kv : gone)
        for (auto i = kv.second.rbegin(); i != kv.second.rend(); ++i) FPDFPage_RemoveAnnot(page(kv.first), *i);
    touched_.clear();
    undo_.clear();
    redo_.clear();
}

namespace {
struct Writer : FPDF_FILEWRITE {
    HANDLE h;
};
}  // namespace

static int writeBlock(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    DWORD done = 0;
    return WriteFile(static_cast<Writer*>(self)->h, data, size, &done, nullptr) && done == size;
}

bool PdfDoc::write(const std::wstring& path, FPDF_DWORD flags, bool withBookmarks) {
    Writer w;
    w.version = 1;
    w.WriteBlock = writeBlock;
    w.h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (w.h == INVALID_HANDLE_VALUE) return false;
    bool ok = FPDF_SaveAsCopy(doc_, &w, flags);
    ok = FlushFileBuffers(w.h) && ok;
    CloseHandle(w.h);
    if (!ok || (withBookmarks && !writeBookmarks(path, bookmarks_, groupIndex_))) return false;
    PdfDoc check;  // 覆寫原檔之前,先確認寫出的檔案能正常開啟
    return check.open(path, password_, false) == FPDF_ERR_SUCCESS && check.pageCount() == pageCount() &&
           (!withBookmarks || (check.bookmarks_ == bookmarks_ && check.outline_.size() == outline_.size()));
}

PdfDoc::SaveResult PdfDoc::save(const std::wstring& target, bool temporary) {
    bool wasDirty = dirty();
    purgeHidden();
    forceDirty_ = wasDirty;
    std::wstring tmp = tempPdfPath();
    // 優先採用增量存檔:原始內容不動,只在檔尾附加註解
    bool marks = bookmarks_ != savedBookmarks_;
    bool ok = write(tmp, FPDF_INCREMENTAL, marks);
    // 重寫整份檔案會讓數位簽章失效,因此有簽章時只接受增量存檔
    if (!ok && FPDF_GetSignatureCount(doc_) <= 0) ok = write(tmp, FPDF_NO_INCREMENTAL, marks);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return marks ? SaveResult::BookmarksFailed : SaveResult::WriteFailed;
    }
    std::wstring oldBacking = backing_;
    std::string pw = password_;
    bool oldTemporary = temporary_;
    close();
    // 直接覆寫內容而非改名取代,保留檔案的權限與雲端硬碟同步關聯
    bool copied = CopyFileW(tmp.c_str(), target.c_str(), FALSE);
    if (copied && open(target, pw, temporary) == FPDF_ERR_SUCCESS) {
        DeleteFileW(tmp.c_str());
    } else {
        // 目標無法寫入:改以暫存檔繼續工作,使用者的標記不會遺失
        copied = false;
        open(tmp, pw, true);
        forceDirty_ = true;
    }
    if (oldTemporary) DeleteFileW(oldBacking.c_str());
    return copied ? SaveResult::Ok : SaveResult::ReplaceFailed;
}
