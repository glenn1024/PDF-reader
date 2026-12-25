; 建置方式見 README。DIST = 內含 PDFReader.exe、pdfium.dll、README.md、licenses 的資料夾
Unicode true
!ifndef VERSION
  !define VERSION "1.0.0"
!endif
!ifndef DIST
  !define DIST "..\dist\PDFReader"
!endif
!ifndef OUT
  !define OUT "PDFReader-Setup-${VERSION}.exe"
!endif
!include MUI2.nsh
!include LogicLib.nsh
!include x64.nsh
!include WinVer.nsh

!define UNINST "Software\Microsoft\Windows\CurrentVersion\Uninstall\PDFReader"
!define APPKEY "Software\Classes\Applications\PDFReader.exe"
!define PROGID "PDFReader.Document"

Name "PDF Reader"
OutFile "${OUT}"
RequestExecutionLevel user  ; 只安裝給目前使用者,不需要系統管理員權限
InstallDir "$LOCALAPPDATA\Programs\PDFReader"
InstallDirRegKey HKCU "${UNINST}" "InstallLocation"
SetCompressor /SOLID lzma
VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=0 "ProductName" "PDF Reader"
VIAddVersionKey /LANG=0 "FileDescription" "PDF Reader Setup"
VIAddVersionKey /LANG=0 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "LegalCopyright" ""

!define MUI_ICON "..\src\app.ico"
!define MUI_UNICON "..\src\app.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\PDFReader.exe"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "TradChinese"

; 程式執行中時檔案無法取代,請使用者先自行關閉(可能有未儲存的標記)
!macro WaitClosed
  ${Do}
    FindWindow $0 "PDFReaderMain"
    ${If} $0 == 0
      ${ExitDo}
    ${EndIf}
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "PDF Reader 正在執行,請先儲存並關閉後再繼續。" /SD IDCANCEL IDRETRY +2
    Abort
  ${Loop}
!macroend

Function .onInit
  ${IfNot} ${RunningX64}
  ${OrIfNot} ${AtLeastWin10}
    MessageBox MB_ICONSTOP "需要 64 位元的 Windows 10 或 Windows 11。" /SD IDOK
    Abort
  ${EndIf}
FunctionEnd

Section "PDF Reader" SecMain
  SectionIn RO
  !insertmacro WaitClosed
  SetOutPath "$INSTDIR"
  File "${DIST}\PDFReader.exe"
  File "${DIST}\pdfium.dll"
  File "${DIST}\README.md"
  SetOutPath "$INSTDIR\licenses"
  File "${DIST}\licenses\*"
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\PDF Reader.lnk" "$INSTDIR\PDFReader.exe"

  ; 加入「開啟檔案」清單,不更動目前的預設 PDF 程式
  WriteRegStr HKCU "${APPKEY}" "FriendlyAppName" "PDF Reader"
  WriteRegStr HKCU "${APPKEY}\shell\open\command" "" '"$INSTDIR\PDFReader.exe" "%1"'
  WriteRegStr HKCU "${APPKEY}\SupportedTypes" ".pdf" ""
  WriteRegStr HKCU "Software\Classes\${PROGID}" "" "PDF 文件"
  WriteRegStr HKCU "Software\Classes\${PROGID}\DefaultIcon" "" "$INSTDIR\PDFReader.exe,0"
  WriteRegStr HKCU "Software\Classes\${PROGID}\shell\open\command" "" '"$INSTDIR\PDFReader.exe" "%1"'
  WriteRegStr HKCU "Software\Classes\.pdf\OpenWithProgids" "${PROGID}" ""

  WriteRegStr HKCU "${UNINST}" "DisplayName" "PDF Reader"
  WriteRegStr HKCU "${UNINST}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST}" "DisplayIcon" "$INSTDIR\PDFReader.exe"
  WriteRegStr HKCU "${UNINST}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINST}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST}" "NoRepair" 1
  SectionGetSize ${SecMain} $0
  WriteRegDWORD HKCU "${UNINST}" "EstimatedSize" $0
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd

Section "桌面捷徑" SecDesktop
  CreateShortcut "$DESKTOP\PDF Reader.lnk" "$INSTDIR\PDFReader.exe"
SectionEnd

Section "Uninstall"
  !insertmacro WaitClosed
  ; 只刪除自己安裝的檔案,資料夾內若有其他東西會保留
  Delete "$INSTDIR\PDFReader.exe"
  Delete "$INSTDIR\pdfium.dll"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\licenses\*"
  RMDir "$INSTDIR\licenses"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  Delete "$SMPROGRAMS\PDF Reader.lnk"
  Delete "$DESKTOP\PDF Reader.lnk"
  DeleteRegKey HKCU "${APPKEY}"
  DeleteRegKey HKCU "Software\Classes\${PROGID}"
  DeleteRegValue HKCU "Software\Classes\.pdf\OpenWithProgids" "${PROGID}"
  DeleteRegKey HKCU "${UNINST}"
  DeleteRegKey HKCU "Software\PDFReader"  ; Google 登入資料
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd
