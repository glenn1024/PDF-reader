// PDF 核心:包裝 PDFium,負責開檔、文字選取、螢光筆註解、復原與存檔。不含任何 UI。
#pragma once
#include <windows.h>
#include <fpdfview.h>
#include <fpdf_annot.h>
#include <fpdf_doc.h>
#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdf_text.h>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "outline.h"

struct TextPos {  // 字元之間的游標位置
    int page = -1, idx = 0;
    bool operator<(const TextPos& o) const { return page != o.page ? page < o.page : idx < o.idx; }
    bool operator==(const TextPos& o) const { return page == o.page && idx == o.idx; }
};

struct CharInfo {
    unsigned ch;
    bool visible;      // 有實際外框(非換行、空白或 PDFium 補上的字元)
    FS_RECTF box;      // 頁面座標,y 向上
    float dx, dy;      // 書寫方向的單位向量
};

struct OutlineItem {
    std::wstring title;
    int depth;
    int page;     // -1 表示沒有可前往的頁面
    float x, y;   // 頁面座標;沒有指定時為 NAN
    bool open;    // PDF 指定預設展開
};

class PdfDoc {
public:
    ~PdfDoc();
    PdfDoc() = default;
    PdfDoc(const PdfDoc&) = delete;
    PdfDoc& operator=(const PdfDoc&) = delete;

    // 回傳 FPDF_ERR_*;FPDF_ERR_SUCCESS 表示成功。
    // temporary = true 時,檔案會在關閉後刪除(例如從雲端下載的暫存檔)。
    unsigned long open(const std::wstring& path, const std::string& password, bool temporary);
    enum class SaveResult { Ok, WriteFailed, BookmarksFailed, ReplaceFailed };
    // temporary 意義同 open()。
    SaveResult save(const std::wstring& target, bool temporary = false);
    const std::wstring& backing() const { return backing_; }  // 目前內容所在的檔案
    void markDirty() { forceDirty_ = true; }

    int pageCount() const { return (int)sizes_.size(); }
    FS_SIZEF pageSize(int i) const { return sizes_[i]; }
    FPDF_PAGE page(int i) { return load(i).page; }
    const std::vector<CharInfo>& chars(int i);

    TextPos nearest(int page, double x, double y);
    bool overText(int page, double x, double y);
    void wordAt(TextPos p, TextPos& a, TextPos& b);
    std::vector<FS_RECTF> lineRects(int page, int from, int to);
    std::wstring text(TextPos a, TextPos b);

    struct NewHighlight { int page; std::vector<FS_RECTF> rects; };
    bool addHighlights(const std::vector<NewHighlight>& items, COLORREF color);
    int highlightAt(int page, double x, double y);  // 找不到回傳 -1
    void recolor(int page, int index, COLORREF color);
    void remove(int page, int index);
    std::vector<int> undo();  // 回傳需要重畫的頁
    std::vector<int> redo();
    bool dirty() const { return forceDirty_ || !undo_.empty() || bookmarks_ != savedBookmarks_; }

    // PDF 自有目錄(不含使用者書籤),依顯示順序排列
    const std::vector<OutlineItem>& outline() const { return outline_; }
    // 使用者書籤,依頁碼排序,每頁最多一個
    const std::vector<Bookmark>& bookmarks() const { return bookmarks_; }
    bool canBookmark() const { return FPDF_GetSecurityHandlerRevision(doc_) < 0; }  // 不支援加密的檔案
    int bookmarkAt(int page) const;  // 找不到回傳 -1
    void toggleBookmark(int page);
    void renameBookmark(int index, const std::wstring& title) { bookmarks_[index].title = title; }

private:
    struct Page {
        FPDF_PAGE page = nullptr;
        FPDF_TEXTPAGE text = nullptr;
        bool charsReady = false;
        std::vector<CharInfo> chars;
        unsigned used = 0;
    };
    struct Edit {
        int page, index;
        bool hiddenBefore, hiddenAfter, recolored;
        COLORREF colorBefore, colorAfter;
    };
    using Group = std::vector<Edit>;

    Page& load(int i);
    void unload(Page& p);
    void close();
    void apply(const Edit& e, bool back);
    std::vector<int> step(std::vector<Group>& from, std::vector<Group>& to, bool back);
    void push(Group g);
    void purgeHidden();
    void readOutline();
    bool write(const std::wstring& path, FPDF_DWORD flags, bool withBookmarks);

    HANDLE file_ = INVALID_HANDLE_VALUE;
    FPDF_FILEACCESS access_{};
    FPDF_DOCUMENT doc_ = nullptr;
    std::wstring backing_;
    std::string password_;
    bool temporary_ = false, forceDirty_ = false;
    std::vector<FS_SIZEF> sizes_;
    std::map<int, Page> pages_;
    unsigned tick_ = 0;
    std::vector<Group> undo_, redo_;
    // 「刪除」在存檔前只是設成隱藏,註解索引因此保持穩定,復原也不會遺失原有內容。
    std::set<std::pair<int, int>> touched_;
    std::vector<OutlineItem> outline_;
    std::vector<Bookmark> bookmarks_, savedBookmarks_;
    int groupIndex_ = -1;
};

std::wstring tempPdfPath();
