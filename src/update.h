// 檢查 GitHub Releases 上的新版本,下載並核對安裝檔。
#pragma once
#include <windows.h>
#include <string>

// 顯示檢查與下載過程。使用者同意更新且安裝檔已下載並核對完成時回傳 true,setup 為安裝檔路徑。
bool downloadUpdate(HWND owner, std::wstring& setup);

// 啟動時清除上次更新留下的安裝檔
void cleanUpdateFiles();
