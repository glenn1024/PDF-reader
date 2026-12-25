// 核心測試:產生一份 PDF,標記、復原、存檔後重新開啟驗證。
#include "pdf.h"
#include <fpdf_transformpage.h>
#include <cmath>
#include <cstdio>
#include <cstring>

static int fails = 0;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); fails++; } } while (0)

struct W : FPDF_FILEWRITE { HANDLE h; };
static int wb(FPDF_FILEWRITE* s, const void* d, unsigned long n) { DWORD o; return WriteFile(((W*)s)->h, d, n, &o, nullptr); }

static void addText(FPDF_DOCUMENT d, FPDF_PAGE p, const wchar_t* t, double x, double y, double deg) {
    FPDF_PAGEOBJECT o = FPDFPageObj_NewTextObj(d, "Helvetica", 14);
    FPDFText_SetText(o, (FPDF_WIDESTRING)t);
    double a = deg * 3.14159265358979 / 180;
    FPDFPageObj_Transform(o, cos(a), sin(a), -sin(a), cos(a), x, y);
    FPDFPage_InsertObject(p, o);
}

static void makeSample(const std::wstring& path) {
    FPDF_DOCUMENT d = FPDF_CreateNewDocument();
    for (int i = 0; i < 12; i++) {
        FPDF_PAGE p = FPDFPage_New(d, i, 595, 842);
        addText(d, p, L"Hello highlight world, first line", 72, 760, 0);
        addText(d, p, L"Second line of sample text", 72, 740, 0);
        if (i == 1) addText(d, p, L"Rotated text sample", 300, 300, 90);
        FPDFPage_GenerateContent(p);
        FPDF_ClosePage(p);
    }
    W w; w.version = 1; w.WriteBlock = wb;
    w.h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    FPDF_SaveAsCopy(d, &w, 0);
    CloseHandle(w.h);
    FPDF_CloseDocument(d);
}

static COLORREF pixel(PdfDoc& d, int page, int x, int y) {  // 頁面座標
    FPDF_BITMAP b = FPDFBitmap_Create(595, 842, 0);
    FPDFBitmap_FillRect(b, 0, 0, 595, 842, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(b, d.page(page), 0, 0, 595, 842, 0, FPDF_ANNOT);
    auto* p = (unsigned char*)FPDFBitmap_GetBuffer(b) + (842 - y) * FPDFBitmap_GetStride(b) + x * 4;
    COLORREF c = RGB(p[2], p[1], p[0]);
    FPDFBitmap_Destroy(b);
    return c;
}

int main(int argc, char** argv) {
    FPDF_InitLibrary();
    std::wstring path = L"測試 sample.pdf";
    makeSample(path);
    const COLORREF Y = RGB(255, 230, 0), G = RGB(120, 220, 120), WHITE = RGB(255, 255, 255);
    {
        PdfDoc d;
        CHECK(d.open(path, "", false) == FPDF_ERR_SUCCESS);
        CHECK(d.pageCount() == 12);
        CHECK(d.text({0, 0}, {0, 5}) == L"Hello");
        auto two = d.lineRects(0, 0, (int)d.chars(0).size());
        CHECK(two.size() == 2);
        auto rot = d.lineRects(1, 0, (int)d.chars(1).size());
        CHECK(rot.size() == 3 && rot[2].top - rot[2].bottom > 80 && rot[2].right - rot[2].left < 25);
        // 旋轉文字:起點在下、終點在上
        CHECK(d.nearest(1, 297, 290).idx < d.nearest(1, 297, 500).idx);
        TextPos a, b;
        d.wordAt(d.nearest(0, 85, 764), a, b);
        CHECK(d.text(a, b) == L"Hello");
        CHECK(d.nearest(0, 500, 764).idx <= 34);  // 拖過行尾仍停在第一行

        FS_RECTF r = two[0];
        int px = (int)r.right - 1, py = (int)r.top - 1;
        CHECK(pixel(d, 0, px, py) == WHITE);
        CHECK(!d.dirty());
        d.addHighlights({{0, two}, {2, {r}}}, Y);
        CHECK(d.dirty() && pixel(d, 0, px, py) == Y && pixel(d, 2, px, py) == Y);
        d.undo();
        CHECK(!d.dirty() && pixel(d, 0, px, py) == WHITE && pixel(d, 2, px, py) == WHITE);
        d.redo();
        int h = d.highlightAt(0, r.left + 5, py);
        CHECK(h == 0 && d.highlightAt(0, 5, 5) == -1);
        d.recolor(0, h, G);
        CHECK(pixel(d, 0, px, py) == G);
        d.undo();
        CHECK(pixel(d, 0, px, py) == Y);
        d.redo();
        d.addHighlights({{3, {r}}}, Y);
        d.remove(3, 0);
        d.addHighlights({{4, {r}}}, Y);
        d.undo();  // 已復原的標記不可寫進檔案
        CHECK(d.save(path) == PdfDoc::SaveResult::Ok);
        CHECK(!d.dirty() && pixel(d, 0, px, py) == G);
        CHECK(FPDFPage_GetAnnotCount(d.page(3)) == 0 && FPDFPage_GetAnnotCount(d.page(4)) == 0);
        // 文字必須透出來(Multiply),不能被蓋住
        bool dark = false;
        for (int x = (int)r.left; x < px; x++) { COLORREF c = pixel(d, 0, x, (int)(r.top + r.bottom) / 2); dark |= GetGValue(c) < 90; }
        CHECK(dark);
        d.remove(2, 0);
        CHECK(d.save(path) == PdfDoc::SaveResult::Ok);
        CHECK(FPDFPage_GetAnnotCount(d.page(2)) == 0 && FPDFPage_GetAnnotCount(d.page(0)) == 1);
        // 目標不可寫:標記要保留,且仍可另存
        d.addHighlights({{5, {r}}}, Y);
        CHECK(d.save(L"no-such-dir\\x.pdf") == PdfDoc::SaveResult::ReplaceFailed);
        CHECK(d.dirty() && pixel(d, 5, px, py) == Y);
        CHECK(d.save(L"copy.pdf") == PdfDoc::SaveResult::Ok && !d.dirty());
        CHECK(pixel(d, 5, px, py) == Y);
    }
    {
        PdfDoc d;
        CHECK(d.open(L"nope.pdf", "", false) == FPDF_ERR_FILE);
        CHECK(d.open(path, "", false) == FPDF_ERR_SUCCESS && FPDFPage_GetAnnotCount(d.page(5)) == 0);
    }
    {   // 書籤:新增、改名、與標記一起存檔、移除
        PdfDoc d;
        CHECK(d.open(path, "", false) == FPDF_ERR_SUCCESS && d.outline().empty() && d.bookmarks().empty());
        d.toggleBookmark(7);
        d.toggleBookmark(2);
        CHECK(d.dirty() && d.bookmarks().size() == 2 && d.bookmarks()[0].page == 2);
        d.renameBookmark(0, L"重點 (A) \\ <b> \U0001F600");
        d.addHighlights({{6, {{72, 700, 200, 680}}}}, Y);
        CHECK(d.save(path) == PdfDoc::SaveResult::Ok && !d.dirty());
        CHECK(d.bookmarks().size() == 2 && d.bookmarks()[0].title == L"重點 (A) \\ <b> \U0001F600" && d.bookmarks()[1].page == 7);
        CHECK(FPDFPage_GetAnnotCount(d.page(6)) == 1 && d.outline().empty());
        d.toggleBookmark(11);
        d.toggleBookmark(2);
        CHECK(d.save(path) == PdfDoc::SaveResult::Ok);
        CHECK(d.bookmarks().size() == 2 && d.bookmarks()[0].page == 7 && d.bookmarks()[1].page == 11);
        d.toggleBookmark(7);
        d.toggleBookmark(11);
        CHECK(d.save(path) == PdfDoc::SaveResult::Ok && d.bookmarks().empty() && d.outline().empty());
        d.toggleBookmark(0);
        CHECK(d.save(path) == PdfDoc::SaveResult::Ok && d.bookmarks().size() == 1);
        d.toggleBookmark(0);
        d.toggleBookmark(0);  // 名稱與頁碼相同,視為沒有變更
        CHECK(!d.dirty());
    }
    for (int i = 1; i < argc; i++) {  // 外部檔案:加上再移除書籤後,原有目錄必須完全相同
        std::wstring f(argv[i], argv[i] + strlen(argv[i]));
        if (f == L"keep") continue;
        PdfDoc d;
        CHECK(d.open(f, "", false) == FPDF_ERR_SUCCESS);
        auto same = [](const std::vector<OutlineItem>& a, const std::vector<OutlineItem>& b) {
            bool ok = a.size() == b.size();
            for (size_t k = 0; ok && k < a.size(); k++) ok = a[k].title == b[k].title && a[k].depth == b[k].depth && a[k].page == b[k].page;
            return ok;
        };
        auto before = d.outline();
        printf("%s: %d outline items, %d pages\n", argv[i], (int)before.size(), d.pageCount());
        d.toggleBookmark(d.pageCount() - 1);
        auto r = d.save(f + L".out.pdf");
        CHECK(r == PdfDoc::SaveResult::Ok && d.bookmarks().size() == 1 && same(before, d.outline()));
        CHECK(d.save(f + L".marked.pdf") == PdfDoc::SaveResult::Ok);
        d.toggleBookmark(d.pageCount() - 1);
        CHECK(d.save(f + L".out.pdf") == PdfDoc::SaveResult::Ok && d.bookmarks().empty() && same(before, d.outline()));
    }
    if (argc < 2) { DeleteFileW(path.c_str()); DeleteFileW(L"copy.pdf"); }
    FPDF_DestroyLibrary();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
