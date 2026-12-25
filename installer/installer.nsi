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
!include FileFunc.nsh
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
Var Update  ; 由程式內的「檢查更新」啟動時為 1

!macro WaitClosed
  ${If} $Update == 1  ; 等待剛才的視窗結束,最多 15 秒
    ${For} $1 1 60
      FindWindow $0 "PDFReaderMain"
      ${If} $0 == 0
        ${ExitFor}
      ${EndIf}
      Sleep 250
    ${Next}
    Sleep 500
  ${EndIf}
  ${Do}
    FindWindow $0 "PDFReaderMain"
    ${If} $0 == 0
      ${ExitDo}
    ${EndIf}
    ${If} $Update == 1  ; 靜默模式下仍要顯示,因此不加 /SD
      MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "還有其他 PDF Reader 視窗開著,請先儲存並關閉後再按「重試」繼續更新。" IDRETRY +2
      Abort
      ${Continue}
    ${EndIf}
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "PDF Reader 正在執行,請先儲存並關閉後再繼續。" /SD IDCANCEL IDRETRY +2
    Abort
  ${Loop}
!macroend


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

Function .onInit
  ${IfNot} ${RunningX64}
  ${OrIfNot} ${AtLeastWin10}
    MessageBox MB_ICONSTOP "需要 64 位元的 Windows 10 或 Windows 11。" /SD IDOK
    Abort
  ${EndIf}
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/UPDATE" $1
  ${IfNot} ${Errors}
    StrCpy $Update 1
    SectionSetFlags ${SecDesktop} 0  ; 更新時不重新建立使用者已刪除的桌面捷徑
  ${EndIf}
FunctionEnd

Function .onInstSuccess
  ${If} $Update == 1
    Exec '"$INSTDIR\PDFReader.exe"'
  ${EndIf}
FunctionEnd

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
