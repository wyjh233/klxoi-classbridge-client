Unicode true
SetCompressor /SOLID lzma
SetCompressorDictSize 32
!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
!include "x64.nsh"
!include "WinVer.nsh"
!include "Win/RestartManager.nsh"
!ifndef STAGE
  !error "STAGE is required"
!endif
!ifndef ROLE
  !error "ROLE is required"
!endif
!ifndef OUTPUT
  !error "OUTPUT is required"
!endif
!ifndef FILE_LIST
  !error "FILE_LIST is required"
!endif
!ifndef BRAND_ICON
  !error "BRAND_ICON is required"
!endif
!include "${FILE_LIST}"
!define REGKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\KoalaTeaching-${ROLE}"
!define LEGACY_REGKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\ClassBridge-${ROLE}"
Var PreviousInstallDir
Var LegacyClassBridgeDir
Var MaintenanceMutex
Var AutoStart

!if "${ROLE}" == "teacher"
  Name "考拉熊电子教室-老师端"
  InstallDir "$PROGRAMFILES64\KoalaTeaching\Teacher"
  !define MAIN_EXE "KoalaTeaching-Teacher.exe"
  !define SHORTCUT "考拉熊电子教室-老师端"
  !define LEGACY_SHORTCUT "考拉熊教学系统 教师端"
  !define LEGACY_CB_SHORTCUT "ClassBridge 教师端"
  !define SETTINGS_SHORTCUT "考拉熊电子教室-老师端设置"
  !define LEGACY_SETTINGS_SHORTCUT "考拉熊教学系统 教师端设置"
  !define LEGACY_CB_SETTINGS_SHORTCUT "ClassBridge 教师端设置"
  !define URL_SCHEME "klxoi-teacher"
!else
  Name "考拉熊电子教室-学生端"
  InstallDir "$PROGRAMFILES64\KoalaTeaching\Student"
  !define MAIN_EXE "KoalaTeaching-Student.exe"
  !define SHORTCUT "考拉熊电子教室-学生端"
  !define LEGACY_SHORTCUT "考拉熊教学系统 学生端"
  !define LEGACY_CB_SHORTCUT "ClassBridge 学生端"
  !define URL_SCHEME "klxoi-student"
!endif
OutFile "${OUTPUT}"
RequestExecutionLevel admin
ShowInstDetails show
ShowUninstDetails show
!define MUI_ICON "${BRAND_ICON}"
!define MUI_UNICON "${BRAND_ICON}"
!define MUI_PAGE_CUSTOMFUNCTION_PRE DirectoryPage
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "SimpChinese"

!macro _ReadInstallDirInView KEY OUTVAR
  ReadRegStr ${OUTVAR} HKLM "${KEY}" "InstallLocation"
  ${If} ${OUTVAR} == ""
    ReadRegStr $0 HKLM "${KEY}" "UninstallString"
    ${If} $0 != ""
      StrCpy $1 $0 1
      ${If} $1 == '$\"'
        StrCpy $0 $0 "" 1
        StrCpy $1 $0 1 -1
        ${If} $1 == '$\"'
          StrCpy $0 $0 -1
        ${EndIf}
      ${EndIf}
      ${GetParent} "$0" ${OUTVAR}
    ${EndIf}
  ${EndIf}
!macroend

!macro ReadInstallDirFromReg KEY OUTVAR
  StrCpy ${OUTVAR} ""
  SetRegView 64
  !insertmacro _ReadInstallDirInView "${KEY}" ${OUTVAR}
  ${If} ${OUTVAR} == ""
    SetRegView 32
    !insertmacro _ReadInstallDirInView "${KEY}" ${OUTVAR}
    SetRegView 64
  ${EndIf}
!macroend

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "考拉熊电子教室需要 64 位 Windows 10/11。"
    Abort
  ${EndIf}
  ${IfNot} ${AtLeastWin10}
    MessageBox MB_OK|MB_ICONSTOP "考拉熊电子教室需要 Windows 10 或更新版本。"
    Abort
  ${EndIf}
  StrCpy $AutoStart "0"
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/AUTOSTART" $1
  ${IfNot} ${Errors}
    StrCpy $AutoStart "1"
  ${EndIf}
  SetShellVarContext all
  SetRegView 64
  !insertmacro ReadInstallDirFromReg "${REGKEY}" $PreviousInstallDir
  ${If} $PreviousInstallDir != ""
    StrCpy $INSTDIR $PreviousInstallDir
  ${EndIf}
  !insertmacro ReadInstallDirFromReg "${LEGACY_REGKEY}" $LegacyClassBridgeDir
FunctionEnd

Function DirectoryPage
  ${If} $PreviousInstallDir != ""
    ; 升级沿用原目录，避免留下两个版本和两套快捷方式。
    StrCpy $INSTDIR $PreviousInstallDir
    Abort
  ${EndIf}
FunctionEnd

Function un.onInit
  SetRegView 64
  SetShellVarContext all
FunctionEnd

!macro StopApplications PREFIX
Function ${PREFIX}StopApplications
  System::Call 'kernel32::CreateMutexW(p0, i0, w "Global\KoalaTeaching-Maintenance-${ROLE}")p.r1 ?e'
  Pop $0
  ${If} $1 == 0
  ${OrIf} $0 == 183
    ${If} $1 != 0
      System::Call 'kernel32::CloseHandle(pr1)'
    ${EndIf}
    MessageBox MB_OK|MB_ICONSTOP "另一个安装或卸载程序正在运行，或无法锁定安装状态。"
    Abort
  ${EndIf}
  StrCpy $MaintenanceMutex $1
  ${If} ${FileExists} "$INSTDIR\veyon-core.dll"
    DetailPrint "正在结束本目录的课堂程序及功能进程…"
    ; 由操作系统按实际占用的文件定位，先正常退出，无响应时终止。
    !insertmacro RestartManager_ShutdownFile "$INSTDIR\veyon-core.dll" $0
    ${If} $0 != 0
      System::Call 'kernel32::CloseHandle(p $MaintenanceMutex)'
      StrCpy $MaintenanceMutex 0
      MessageBox MB_OK|MB_ICONSTOP "无法结束正在运行的课堂程序（错误 $0）。请关闭程序后重试。"
      Abort
    ${EndIf}
  ${EndIf}
FunctionEnd
!macroend
!insertmacro StopApplications ""
!insertmacro StopApplications "un."

Function StopLegacyClassBridge
  ${If} $LegacyClassBridgeDir != ""
  ${AndIf} ${FileExists} "$LegacyClassBridgeDir\veyon-core.dll"
    DetailPrint "正在结束旧版 ClassBridge 程序及功能进程…"
    !insertmacro RestartManager_ShutdownFile "$LegacyClassBridgeDir\veyon-core.dll" $0
    ${If} $0 != 0
      System::Call 'kernel32::CloseHandle(p $MaintenanceMutex)'
      StrCpy $MaintenanceMutex 0
      MessageBox MB_OK|MB_ICONSTOP "无法结束旧版 ClassBridge 程序（错误 $0）。请关闭旧版程序后重试。"
      Abort
    ${EndIf}
  ${EndIf}
FunctionEnd

!if "${ROLE}" == "teacher"
!macro DemoFirewallRule SUFFIX PROGRAM
  ; 规则限定本安装目录和本地子网，升级时更新，卸载时仅删除自身规则。
  nsExec::ExecToStack '"$SYSDIR\netsh.exe" advfirewall firewall delete rule name="KoalaTeaching-Teacher-Demo-${SUFFIX}" program="$INSTDIR\${PROGRAM}"'
  Pop $0
  Pop $1
  nsExec::ExecToStack '"$SYSDIR\netsh.exe" advfirewall firewall add rule name="KoalaTeaching-Teacher-Demo-${SUFFIX}" dir=in action=allow program="$INSTDIR\${PROGRAM}" protocol=TCP remoteip=LocalSubnet profile=any enable=yes'
  Pop $0
  Pop $1
  ${If} $0 != 0
    DetailPrint "局域网演示防火墙规则 ${SUFFIX} 写入失败：$0 $1"
    MessageBox MB_OK|MB_ICONEXCLAMATION "局域网演示防火墙规则写入失败（$0）。请在 Windows 防火墙中允许 $INSTDIR\${PROGRAM} 接收本地子网的 TCP 连接。" /SD IDOK
  ${EndIf}
!macroend
!endif

!macro _CleanupShortcutsInContext
  Delete "$DESKTOP\${SHORTCUT}.lnk"
  Delete "$DESKTOP\${LEGACY_SHORTCUT}.lnk"
  Delete "$DESKTOP\${LEGACY_CB_SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\考拉熊电子教室\${SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\KoalaTeaching\${SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\KoalaTeaching\${LEGACY_SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\ClassBridge\${SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\ClassBridge\${LEGACY_SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\ClassBridge\${LEGACY_CB_SHORTCUT}.lnk"
!if "${ROLE}" == "teacher"
  Delete "$SMPROGRAMS\考拉熊电子教室\${SETTINGS_SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\KoalaTeaching\${LEGACY_SETTINGS_SHORTCUT}.lnk"
  Delete "$SMPROGRAMS\ClassBridge\${LEGACY_CB_SETTINGS_SHORTCUT}.lnk"
!endif
  RMDir "$SMPROGRAMS\考拉熊电子教室"
  RMDir "$SMPROGRAMS\KoalaTeaching"
  RMDir "$SMPROGRAMS\ClassBridge"
!macroend

!macro CleanupAllShortcuts
  SetShellVarContext current
  !insertmacro _CleanupShortcutsInContext
  SetShellVarContext all
  !insertmacro _CleanupShortcutsInContext
!macroend

Section "安装"
  ${If} $AutoStart == "1"
    SetAutoClose true
  ${EndIf}
  Call StopApplications
  ${If} $LegacyClassBridgeDir != ""
    Call StopLegacyClassBridge
!if "${ROLE}" == "teacher"
    nsExec::ExecToStack '"$SYSDIR\netsh.exe" advfirewall firewall delete rule name="ClassBridge-Teacher-Demo-Master" program="$LegacyClassBridgeDir\veyon-master.exe"'
    Pop $0
    Pop $1
    nsExec::ExecToStack '"$SYSDIR\netsh.exe" advfirewall firewall delete rule name="ClassBridge-Teacher-Demo-Worker" program="$LegacyClassBridgeDir\veyon-worker.exe"'
    Pop $0
    Pop $1
!endif
    ${If} ${FileExists} "$LegacyClassBridgeDir\uninstall.exe"
    ${AndIf} ${FileExists} "$LegacyClassBridgeDir\veyon-core.dll"
      DetailPrint "正在清理旧版 ClassBridge 安装…"
      ExecWait '"$LegacyClassBridgeDir\uninstall.exe" /S _?=$LegacyClassBridgeDir' $0
      Delete "$LegacyClassBridgeDir\uninstall.exe"
      RMDir "$LegacyClassBridgeDir"
    ${EndIf}
    SetRegView 64
    DeleteRegKey HKLM "${LEGACY_REGKEY}"
    SetRegView 32
    DeleteRegKey HKLM "${LEGACY_REGKEY}"
    SetRegView 64
  ${EndIf}
  SetOutPath "$INSTDIR"
  ; 清理旧版本遗留的证书与早期组件文件，避免旧自签 CA 或废弃配置残留。
  Delete "$INSTDIR\relay-ca.pem"
  Delete "$INSTDIR\frpc.exe"
  Delete "$INSTDIR\frps.toml"
  Delete "$INSTDIR\frpc.toml"
  Delete "$INSTDIR\teacher.json"
  Delete "$INSTDIR\student.json"
  Delete "$INSTDIR\session.json"
!if "${ROLE}" != "teacher"
  Delete "$INSTDIR\KoalaTeaching-Teacher.exe"
  Delete "$INSTDIR\KoalaTeaching-Settings.exe"
  Delete "$INSTDIR\veyon-configurator.exe"
!endif
  SetOverwrite on
  File /r /x classroom.json /x relay-ca.pem /x display-defaults.json "${STAGE}\*"
  ; 部署配置与证书作为同一安装包内容一起更新。
  SetOverwrite on
  File "${STAGE}\classroom.json"
  File /nonfatal "${STAGE}\relay-ca.pem"
!if "${ROLE}" == "teacher"
  File "${STAGE}\display-defaults.json"
!endif
  SetOverwrite on
!if "${ROLE}" == "teacher"
  ; 初始化教师画质设置；部署配置和证书使用本次安装包。
  ClearErrors
  ExecWait '"$INSTDIR\KoalaTeaching-Student.exe" --initialize-display-settings' $0
  ${If} ${Errors}
  ${OrIf} $0 != 0
    System::Call 'kernel32::CloseHandle(p $MaintenanceMutex)'
    MessageBox MB_OK|MB_ICONSTOP "默认画质初始化失败，请检查安装权限和 display-defaults.json。"
    SetErrorLevel 1
    Abort
  ${EndIf}
!endif
  ; 快捷方式统一创建到所有用户的桌面和开始菜单。
  !insertmacro CleanupAllShortcuts
  CreateDirectory "$SMPROGRAMS\考拉熊电子教室"
  CreateShortcut "$SMPROGRAMS\考拉熊电子教室\${SHORTCUT}.lnk" "$INSTDIR\${MAIN_EXE}"
  CreateShortcut "$DESKTOP\${SHORTCUT}.lnk" "$INSTDIR\${MAIN_EXE}"
!if "${ROLE}" == "teacher"
  CreateShortcut "$SMPROGRAMS\考拉熊电子教室\${SETTINGS_SHORTCUT}.lnk" "$INSTDIR\KoalaTeaching-Settings.exe"
!endif
  WriteUninstaller "$INSTDIR\uninstall.exe"
  SetRegView 32
  DeleteRegKey HKLM "${REGKEY}"
  SetRegView 64
  WriteRegStr HKLM "${REGKEY}" "DisplayName" "${SHORTCUT}"
  WriteRegStr HKLM "${REGKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${REGKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${REGKEY}" "DisplayIcon" "$INSTDIR\${MAIN_EXE},0"
  WriteRegStr HKLM "${REGKEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKLM "${REGKEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKLM "${REGKEY}" "NoModify" 1
  WriteRegDWORD HKLM "${REGKEY}" "NoRepair" 1
  ; 注册独立角色 URL Scheme（同机安装教师端与学生端互不覆盖）
  WriteRegStr HKLM "Software\Classes\${URL_SCHEME}" "" "URL:${SHORTCUT}"
  WriteRegStr HKLM "Software\Classes\${URL_SCHEME}" "URL Protocol" ""
  WriteRegStr HKLM "Software\Classes\${URL_SCHEME}\DefaultIcon" "" "$INSTDIR\${MAIN_EXE},0"
  WriteRegStr HKLM "Software\Classes\${URL_SCHEME}\shell\open\command" "" '"$INSTDIR\${MAIN_EXE}" "%1"'
!if "${ROLE}" == "teacher"
  !insertmacro DemoFirewallRule "Master" "KoalaTeaching-Teacher.exe"
  !insertmacro DemoFirewallRule "Worker" "veyon-worker.exe"
!endif
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
  System::Call 'kernel32::CloseHandle(p $MaintenanceMutex)'
  ${If} $AutoStart == "1"
    ; 通过 explorer.exe 以普通桌面用户身份降权重启，避免客户端继承安装器的管理员令牌
    Exec '"$WINDIR\explorer.exe" "$INSTDIR\${MAIN_EXE}"'
  ${EndIf}
SectionEnd

Section "Uninstall"
  Call un.StopApplications
!if "${ROLE}" == "teacher"
  nsExec::ExecToStack '"$SYSDIR\netsh.exe" advfirewall firewall delete rule name="KoalaTeaching-Teacher-Demo-Master" program="$INSTDIR\KoalaTeaching-Teacher.exe"'
  Pop $0
  Pop $1
  nsExec::ExecToStack '"$SYSDIR\netsh.exe" advfirewall firewall delete rule name="KoalaTeaching-Teacher-Demo-Worker" program="$INSTDIR\veyon-worker.exe"'
  Pop $0
  Pop $1
!endif
  ; 删除编译安装包时确定的文件，保留安装目录内额外保存的用户文件。
  !insertmacro RemoveInstalledFiles
  Delete "$INSTDIR\relay-ca.pem"
  !insertmacro CleanupAllShortcuts
  SetRegView 32
  DeleteRegKey HKLM "${REGKEY}"
  SetRegView 64
  DeleteRegKey HKLM "${REGKEY}"
  ReadRegStr $0 HKLM "Software\Classes\${URL_SCHEME}\shell\open\command" ""
  ${If} $0 == '"$INSTDIR\${MAIN_EXE}" "%1"'
    DeleteRegKey HKLM "Software\Classes\${URL_SCHEME}"
  ${EndIf}
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
  System::Call 'kernel32::CloseHandle(p $MaintenanceMutex)'
  ${If} $AutoStart == "1"
    ; 通过 explorer.exe 以普通桌面用户身份降权重启，避免客户端继承安装器的管理员令牌
    Exec '"$WINDIR\explorer.exe" "$INSTDIR\${MAIN_EXE}"'
  ${EndIf}
SectionEnd
