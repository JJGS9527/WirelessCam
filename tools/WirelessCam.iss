; Compile with tools\package.ps1 -Configuration Release -PcOnly -Installer
[Setup]
AppId=JJGS9527.WirelessCam
AppName=WirelessCam
AppVersion={#AppVersion}
AppPublisher=JJGS9527
AppPublisherURL=https://github.com/JJGS9527/WirelessCam
AppSupportURL=https://github.com/JJGS9527/WirelessCam/issues
AppUpdatesURL=https://github.com/JJGS9527/WirelessCam/releases
VersionInfoVersion={#AppVersion}.0
VersionInfoDescription=WirelessCam for Windows
SetupIconFile={#AppIcon}
UninstallDisplayIcon={app}\WirelessCam.exe
CreateUninstallRegKey=not LocalOnly
DefaultDirName={localappdata}\Programs\WirelessCam
DefaultGroupName=WirelessCam
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19045
WizardStyle=modern
Compression=lzma2/fast
SolidCompression=yes
DisableProgramGroupPage=yes
AllowNoIcons=yes
CloseApplications=no
RestartApplications=no
ShowLanguageDialog=auto
LanguageDetectionMethod=uilanguage
OutputBaseFilename=WirelessCam-{#AppVersion}-win-x64-setup

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "zh"; MessagesFile: "compiler:Default.isl"

[LangOptions]
zh.LanguageName=简体中文
zh.LanguageID=$0804

[Messages]
zh.SetupAppTitle=安装
zh.SetupWindowTitle=安装 %1
zh.UninstallAppTitle=卸载
zh.UninstallAppFullTitle=卸载 %1
zh.ExitSetupTitle=退出安装
zh.ExitSetupMessage=安装尚未完成，确定要退出吗？
zh.ButtonBack=上一步(&B)
zh.ButtonNext=下一步(&N)
zh.ButtonInstall=安装(&I)
zh.ButtonOK=确定
zh.ButtonCancel=取消
zh.ButtonYes=是(&Y)
zh.ButtonNo=否(&N)
zh.ButtonFinish=完成(&F)
zh.ButtonBrowse=浏览(&B)…
zh.ButtonWizardBrowse=浏览(&R)…
zh.ButtonNewFolder=新建文件夹(&M)
zh.WizardSelectDir=选择安装位置
zh.SelectDirDesc=将 [name] 安装到哪里？
zh.SelectDirLabel3=程序将安装到以下文件夹。
zh.SelectDirBrowseLabel=单击“下一步”继续。如需更换安装位置，请单击“浏览”。
zh.DiskSpaceGBLabel=至少需要 [gb] GB 可用空间。
zh.DiskSpaceMBLabel=至少需要 [mb] MB 可用空间。
zh.BrowseDialogTitle=选择文件夹
zh.BrowseDialogLabel=请选择安装位置，然后单击“确定”。
zh.WizardSelectTasks=快捷方式
zh.SelectTasksDesc=设置 [name] 的快捷方式
zh.SelectTasksLabel2=选择需要的快捷方式，然后单击“下一步”。
zh.WizardReady=准备安装
zh.ReadyLabel1=即将为当前用户安装 [name]。
zh.ReadyLabel2a=单击“安装”继续，或单击“上一步”更改设置。
zh.ReadyLabel2b=单击“安装”继续。
zh.ReadyMemoDir=安装位置
zh.ReadyMemoGroup=开始菜单
zh.ReadyMemoTasks=附加任务
zh.WizardPreparing=正在准备安装
zh.PreparingDesc=正在准备安装 [name]。
zh.WizardInstalling=正在安装
zh.InstallingLabel=正在安装 [name]，请稍候。
zh.StatusExtractFiles=正在解压文件…
zh.StatusCreateIcons=正在创建快捷方式…
zh.FinishedHeadingLabel=[name] 已安装
zh.FinishedLabelNoIcons=打开安装目录中的 WirelessCam.exe 即可开始。
zh.FinishedLabel=从开始菜单打开“无线相机”即可连接手机。只想试用界面时，请选择“演示模式”。
zh.ClickFinish=单击“完成”退出安装程序。
zh.ConfirmUninstall=确定要卸载 %1 吗？请先关闭应用。自行录制的素材将保留。
zh.UninstalledAll=%1 已卸载。
zh.UninstallStatusLabel=正在卸载 %1，请稍候。

[CustomMessages]
en.Main=WirelessCam
en.Demo=WirelessCam Demo
en.Offline=WirelessCam Offline Editor
en.Screen=WirelessCam Screen Recorder
en.Panel=Copy Codex panel address
en.Desktop=Create a desktop shortcut
zh.Main=无线相机
zh.Demo=无线相机 · 演示模式
zh.Offline=无线相机 · 离线剪辑
zh.Screen=无线相机 · 屏幕录制
zh.Panel=无线相机 · 复制 Codex 面板地址
zh.Desktop=创建桌面快捷方式

[Tasks]
Name: "desktopicon"; Description: "{cm:Desktop}"; Flags: unchecked; Check: not LocalOnly

[Files]
; Stage contains the explicit package.ps1 allowlist used in the tested ZIP.
Source: "{#Stage}\*"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{cm:Main}"; Filename: "{app}\WirelessCam.exe"; WorkingDir: "{app}"; Check: not LocalOnly
Name: "{group}\{cm:Offline}"; Filename: "{app}\WirelessCam.exe"; Parameters: "--offline"; WorkingDir: "{app}"; Check: not LocalOnly
Name: "{group}\{cm:Screen}"; Filename: "{app}\WirelessCam.exe"; Parameters: "--screen"; WorkingDir: "{app}"; Check: not LocalOnly
Name: "{group}\{cm:Demo}"; Filename: "{app}\WirelessCam.exe"; Parameters: "--demo"; WorkingDir: "{app}"; Check: not LocalOnly
Name: "{group}\{cm:Panel}"; Filename: "{app}\复制 Codex 面板地址.cmd"; WorkingDir: "{app}"; IconFilename: "{app}\WirelessCam.exe"; Check: not LocalOnly
Name: "{userdesktop}\{cm:Main}"; Filename: "{app}\WirelessCam.exe"; WorkingDir: "{app}"; Tasks: desktopicon; Check: not LocalOnly

[Code]
// /LOCALONLY=1 keeps the uninstaller in the destination and skips system
// registration and shortcuts. Use a fresh /DIR for isolated installation tests.
function LocalOnly: Boolean;
begin
  Result := ExpandConstant('{param:LOCALONLY|0}') = '1';
end;
