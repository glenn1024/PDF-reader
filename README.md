# PDF Reader

極輕量的 Windows PDF 閱讀器:開啟就能看,拖曳就能畫螢光筆。

- 原生 Win32 程式,執行檔約 0.4 MB,加上 PDFium(Chrome 使用的 PDF 引擎)約 8 MB
- 螢光筆存成標準 PDF 註解,可在 macOS 預覽程式、Acrobat、Edge 等閱讀器檢視
- 需要 Windows 10(1703 以上)或 Windows 11,64 位元

## 使用方式

到 [Releases](https://github.com/glenn1024/PDF-reader/releases/latest) 下載 `PDFReader-Setup-*.exe` 安裝(不需要系統管理員權限),或下載 zip 免安裝版。
程式沒有數位簽章,若出現 SmartScreen 警告,請按「其他資訊」→「仍要執行」。

使用免安裝版時,把 `PDFReader.exe` 和 `pdfium.dll` 放在同一個資料夾,執行 `PDFReader.exe`。
想設為預設程式:在 PDF 檔上按右鍵 →「開啟檔案」→「選擇其他應用程式」→ 選 PDF Reader。

螢光筆有兩種用法:

1. 先選取文字,再點工具列上的顏色。
2. 先點顏色開啟螢光筆模式,之後拖曳過的文字會直接標記;再點一次同色或按 Esc 關閉。

在標記上按右鍵可以改色或移除。掃描的 PDF 沒有文字可選,螢光筆模式下可直接框選範圍。

可以同時開啟多個檔案,每個檔案一個分頁:在開啟視窗選多個檔案、一次拖入多個檔案,或在檔案總管再開啟其他 PDF,都會加到同一個視窗。分頁可拖曳調整順序,按滑鼠中鍵關閉;圓點表示有未儲存的變更。

點「目錄」可打開側邊欄,顯示 PDF 自有的目錄與你加的書籤,右側是頁碼,點選即可跳轉;捲動時會標示目前讀到的章節。「書籤」按鈕(Ctrl+B)可將目前頁面加入或移出書籤;在側邊欄的書籤上按右鍵可重新命名或移除。書籤會在儲存時寫進 PDF 標準目錄的「我的書籤」項目下,其他閱讀器也看得到。加密的 PDF 無法加入書籤。

點「最近」(Ctrl+R)可從最近開啟的 15 個檔案中選擇;還沒開啟檔案時,畫面中央也會列出,按右鍵可移除單一項目。紀錄只存在這台電腦,可在「最近」選單中清除。

啟動程式時預設顯示起始畫面。在「最近」選單選「啟動時繼續上次開啟的檔案」(或勾選起始畫面下方的同名選項),之後會還原上次關閉時的所有分頁與位置;直接點兩下 PDF 開啟時只會開啟該檔案。

再次開啟同一個檔案時,會回到上次關閉時的位置與縮放。記錄只存在這台電腦(最近 500 個檔案);檔案改名或搬移後會從頭開始。

點「檢查更新」會查詢 GitHub 上的最新版本;使用安裝版時可直接下載、安裝並重新開啟。程式不會自行在背景檢查。更新功能需要 GitHub 上的發佈頁面是公開的。

| 快速鍵 | 功能 |
| --- | --- |
| Ctrl+O / Ctrl+D | 開啟本機檔案 / Google 雲端硬碟 |
| Ctrl+R | 最近開啟的檔案 |
| Ctrl+Tab / Ctrl+Shift+Tab | 下一個 / 上一個分頁 |
| Ctrl+W | 關閉分頁(只剩一個時關閉視窗) |
| Ctrl+S / Ctrl+Shift+S | 儲存 / 另存新檔 |
| Ctrl+H | 標記選取的文字,或切換螢光筆模式 |
| Ctrl+T / Ctrl+B | 顯示目錄側邊欄 / 將目前頁面加入或移出書籤 |
| Ctrl+Z / Ctrl+Y | 復原 / 重做螢光筆標記(到上次儲存為止) |
| Ctrl+C | 複製文字 |
| Ctrl+滾輪、Ctrl +/- | 縮放 |
| Ctrl+0 / Ctrl+1 | 符合寬度 / 100% |
| ← / → | 上一頁 / 下一頁 |
| Shift+← / Shift+→ | 放大時左右捲動 |
| Ctrl+G | 前往頁面 |

## Google 雲端硬碟

### 方法一:Google 雲端硬碟電腦版(建議,不需設定)

1. 安裝 [Google 雲端硬碟電腦版](https://www.google.com/drive/download/) 並登入。
2. 在 PDF Reader 點「Google 雲端」,就會直接開啟你的雲端硬碟資料夾。

按 Ctrl+S 儲存的標記會由 Google 的程式自動同步回雲端。

### 方法二:自己的 OAuth 用戶端(進階)

不必安裝其他軟體,但 Google 要求每個程式有自己的 OAuth 用戶端,所以第一次需要設定:

1. 到 [Google Cloud Console](https://console.cloud.google.com/) 建立專案。
2. 在「API 和服務」→「程式庫」啟用 **Google Drive API**。
3. 設定 OAuth 同意畫面:使用者類型選「外部」。完成後到[「目標對象」頁面](https://console.cloud.google.com/auth/audience)按「**發布應用程式**」,或在同一頁的「測試使用者」加入要登入的 Google 帳號。兩者都沒做,登入時會出現「403: access_denied」。
4. 在「憑證」建立 OAuth 用戶端 ID,應用程式類型選 **電腦版應用程式**。
5. 在程式中按住 Shift 點「Google 雲端」,貼上用戶端 ID 與密鑰,再於瀏覽器登入。

注意事項:

- 停在「測試」狀態時,只有測試使用者能登入,而且每 7 天要重新登入一次。發布後沒有這兩個限制,但登入時會出現「Google 尚未驗證這個應用程式」,請按「進階」→「前往(應用程式名稱)」繼續。未經驗證的應用程式最多供 100 個帳號使用。
- 在標記後按 Ctrl+S 會直接更新雲端上的原檔;要存在電腦請用 Ctrl+Shift+S。若檔案在你開啟之後被別人改過,會先詢問是否覆寫。
- 覆寫後仍可在 Google 雲端硬碟的「管理版本」找回舊版(Google 預設保留 30 天)。
- 為了更新你原有的檔案,登入時會要求「查看、編輯、建立及刪除雲端硬碟檔案」權限(`drive`);範圍較小的權限無法列出並更新你原有的檔案。程式只會列出 PDF、下載你選的檔案,以及更新你按下儲存的那個檔案。
- 憑證以 Windows 帳號加密(DPAPI),存在 `HKCU\Software\PDFReader`。
- 要重新設定,請按住 Shift 再點「Google 雲端」。

## 建置

需要 CMake 3.20 以上;PDFium 會自動下載並驗證雜湊值。

Windows(Visual Studio 2022):

```
cmake -B build -A x64
cmake --build build --config Release
```

Linux 交叉編譯(`g++-mingw-w64-x86-64`):

```
cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake -DBUILD_TESTS=ON
cmake --build build
```

`core_test.exe` 會測試標記、復原、存檔與選字;`tests/ui_test.ps1` 會在 Windows 上實際操作側邊欄與分頁。

製作安裝檔與 zip(需要 NSIS):

```
installer/package.sh 1.0.0 build out
```

## 發佈新版本

每次推送都會自動編譯,並在 Windows 上測試。要發佈時,到 GitHub 的 **Actions** →「Build and release」→ **Run workflow**,填入版本號後執行;測試通過才會建立 release。

| 檔案 | 內容 |
| --- | --- |
| `src/pdf.*` | PDF 核心:選字、螢光筆、復原、存檔 |
| `src/outline.*` | 把書籤寫入 PDF 目錄 |
| `src/update.*` | 檢查與下載更新 |
| `src/net.*` | HTTPS、JSON、雜湊 |
| `src/drive.*` | Google 登入、檔案清單、下載、存回 |
| `src/main.cpp` | 視窗、工具列、頁面顯示與操作 |
| `installer/` | 安裝程式與打包腳本 |
| `.github/workflows/release.yml` | 自動測試與發佈 |
