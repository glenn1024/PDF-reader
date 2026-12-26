// Google 雲端硬碟:OAuth 登入(系統瀏覽器 + PKCE)、列出 PDF、下載、存回原檔。
#pragma once
#include <windows.h>
#include <string>

struct DriveFile {
    std::string id;
    std::string md5;  // 最近一次下載或上傳時的內容,用來偵測雲端版本是否被改過
    std::wstring name;
    std::wstring tempPath;  // 下載後的暫存檔,由呼叫者負責刪除
};

// 是否已用自己的 OAuth 用戶端登入過
bool driveLoggedIn();

// 「Google 雲端硬碟電腦版」的所在位置(例如 G:\\);找不到時回傳空字串。
std::wstring driveDesktopFolder();

// 顯示挑選視窗。使用者選好檔案且下載完成時回傳 true。
bool pickDriveFile(HWND owner, DriveFile& out);

// 依 file.id 重新下載(顯示進度),成功時填入 tempPath 與 md5。失敗時已向使用者說明原因。
bool downloadDriveFile(HWND owner, DriveFile& file);

// 以 path 的內容更新雲端上的同一個檔案(顯示進度)。失敗時已向使用者說明原因。
bool uploadDriveFile(HWND owner, DriveFile& file, const std::wstring& path);
