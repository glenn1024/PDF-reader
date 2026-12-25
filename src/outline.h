// 把使用者的書籤寫進 PDF 標準目錄(/Outlines)。PDFium 只提供讀取,因此以附加增量區段的方式自行寫入。
#pragma once
#include <string>
#include <vector>

struct Bookmark {
    int page;
    std::wstring title;
    bool operator==(const Bookmark& o) const { return page == o.page && title == o.title; }
};

// 使用者書籤集中放在目錄最上層、名稱為此的項目底下
extern const wchar_t* const kBookmarkGroup;

// 直接在 file 檔尾附加內容。groupIndex 是現有群組在最上層的順序,沒有則為 -1。
// 只支援未加密、使用傳統交叉參照表的檔案;其他情況回傳 false,且不更動檔案。
bool writeBookmarks(const std::wstring& file, const std::vector<Bookmark>& marks, int groupIndex);
