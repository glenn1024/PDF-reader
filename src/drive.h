// Google 雲端硬碟:OAuth 登入(系統瀏覽器 + PKCE)、列出 PDF、下載。僅要求唯讀權限。
#pragma once
#include <windows.h>
#include <string>

struct DriveFile {
    std::wstring name;
    std::wstring tempPath;  // 下載後的暫存檔,由呼叫者負責刪除
};

// 顯示挑選視窗。使用者選好檔案且下載完成時回傳 true。
bool pickDriveFile(HWND owner, DriveFile& out);
