; SPDX-License-Identifier: AGPL-3.0-only
; Copyright (C) 2026 keunsoolee
; **************************************************************************************
; 파일: installer/HomePrintBridge.iss
; 기능: 설치 파일을 만드는 Inno Setup 스크립트. 파일 복사, 서비스 등록, 제거를 처리한다.
; 버전: 1.1.1
;
; [수정 이력]
; 1.0.0  2026-12-25  최초 작성
; 1.1.0  2026-12-26  프로그램 버전을 1.1.0으로 올림
;                    [UninstallDelete]: 제거할 때 기기 목록(devices.ini) 삭제
; 1.1.1  2026-12-26  SourceUrl: 공개 저장소 주소 입력
; **************************************************************************************
#define AppVer "1.1.0"
#define AppCopyright "Copyright (C) 2026 keunsoolee"
#define AppPublisher "keunsoolee"
; 공개 저장소 주소. 비어 있으면 설치 정보에 넣지 않는다 (src/product.h의 PRODUCT_SOURCE_URL과 같게)
#define SourceUrl "https://github.com/tron-general/HomePrintBridge"
#define AppGuid "{7B1D0E52-93C4-4C0B-8A57-2E6F4D19A8C3}"
#define AppName "HomePrint Bridge"
#define AppId2 "HomePrintBridge"
#define TrayId "HomePrintTray"
; 이름을 바꾸기 전 버전 (같은 AppId). 업그레이드할 때 정리한다
#define PrevId "AirPrintBridge"
#define PrevTray "AirPrintTray"
#define PrevDirName "AirPrint Bridge"
; 같은 서비스 이름을 쓰는 이전(다른) 제품의 제거 정보 키
#define OldKey "Software\Microsoft\Windows\CurrentVersion\Uninstall\{D370A1A2-5678-4321-ABCD-B1C2A3D4E5F6}_is1"

[Setup]
AppId={{{#Copy(AppGuid, 2)}
AppName={#AppName}
AppVersion={#AppVer}
AppPublisher={#AppPublisher}
AppCopyright={#AppCopyright}
#if SourceUrl != ""
AppPublisherURL={#SourceUrl}
#endif
AppVerName={#AppName} {#AppVer}
VersionInfoVersion={#AppVer}
DefaultDirName={code:DefaultDir}
UsePreviousAppDir=no
DefaultGroupName={#AppName}
UsePreviousGroup=no
UninstallLogMode=overwrite
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir=..\dist
OutputBaseFilename={#AppId2}_Setup_{#AppVer}
UninstallDisplayIcon={app}\{#AppId2}.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
CloseApplications=no

[Languages]
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
ko.Tray=프린터 공유 켜기/끄기
en.Tray=Turn printer sharing on or off
ko.Status=프린터 공유 상태 보기
en.Status=Printer sharing status
ko.OldFound=같은 포트(631)를 사용하는 다른 AirPrint Bridge 프로그램이 설치되어 있습니다.%n%n두 프로그램을 함께 사용할 수 없습니다. 기존 프로그램을 제거하고 계속할까요?
en.OldFound=Another AirPrint Bridge product using the same port (631) is installed.%n%nBoth cannot be used together. Remove it and continue?
ko.OldKept=기존 AirPrint Bridge가 제거되지 않아 설치를 중단했습니다.
en.OldKept=Setup stopped because the existing AirPrint Bridge was not removed.
ko.StopFail=실행 중인 프린터 공유 서비스를 중지하지 못했습니다.
en.StopFail=Could not stop the running printer sharing service.
ko.SvcFail=서비스를 등록하거나 시작하지 못했습니다. 오류 코드: %1
en.SvcFail=Could not register or start the service. Error code: %1
ko.SvcStep=서비스를 등록하고 시작하는 중...
en.SvcStep=Registering and starting the service...

[Files]
Source: "..\build\Release\{#AppId2}.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\Release\{#TrayId}.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[Registry]
Root: HKLM64; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "{#PrevId}Tray"; Flags: deletevalue
; 로그인할 때 아이콘 자동 시작 (모든 사용자, 일반 권한)
Root: HKLM64; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#AppId2}Tray"; ValueData: """{app}\{#TrayId}.exe"" --tray"; Flags: uninsdeletevalue

[Icons]
Name: "{group}\{cm:Tray}"; Filename: "{app}\{#TrayId}.exe"
Name: "{group}\{cm:Status}"; Filename: "{app}\{#AppId2}.exe"; Parameters: "--status"; Flags: runminimized
Name: "{group}\{cm:UninstallProgram,{#AppName}}"; Filename: "{uninstallexe}"

[Run]
Filename: "{app}\{#TrayId}.exe"; Parameters: "--tray"; Flags: nowait runasoriginaluser
Filename: "{app}\{#AppId2}.exe"; Parameters: "--status"; Description: "{cm:Status}"; Flags: postinstall nowait skipifsilent runhidden runasoriginaluser

[UninstallRun]
Filename: "{app}\{#AppId2}.exe"; Parameters: "--uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveService"

[UninstallDelete]
Type: filesandordirs; Name: "{commonappdata}\{#AppId2}\spool"
Type: files; Name: "{commonappdata}\{#AppId2}\{#AppId2}.log*"
Type: files; Name: "{commonappdata}\{#AppId2}\mdns_names.txt"
Type: files; Name: "{commonappdata}\{#AppId2}\status.txt*"
Type: files; Name: "{commonappdata}\{#AppId2}\disabled"
; 기기의 MAC 주소는 개인 정보이므로 남기지 않는다
Type: files; Name: "{commonappdata}\{#AppId2}\devices.ini*"

[Code]
{***************************************************************
  같은 포트를 쓰는 다른 제품(OldKey)이 설치되어 있는지 확인한다.
  반환: 설치되어 있으면 True
***************************************************************}
function OldInstalled: Boolean;
begin
  Result := RegKeyExists(HKLM64, '{#OldKey}') or RegKeyExists(HKLM32, '{#OldKey}');
end;

{*******************************************************************************
  OldKey 제품의 제거 프로그램을 창 없이 실행하고 끝날 때까지 최대 60초 기다린다.
  반환: 제거되었으면 True. 실행하지 못했거나 시간이 지나면 False
*******************************************************************************}
function RemoveOld: Boolean;
var
  Cmd: String;
  Code, I: Integer;
begin
  Result := False;
  if not RegQueryStringValue(HKLM64, '{#OldKey}', 'UninstallString', Cmd) then
    if not RegQueryStringValue(HKLM32, '{#OldKey}', 'UninstallString', Cmd) then
      Exit;
  if not Exec(RemoveQuotes(Cmd), '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART', '', SW_HIDE, ewWaitUntilTerminated, Code) then
    Exit;
  { 제거 프로그램은 임시 폴더의 복사본으로 다시 실행되므로 제거 정보가 사라질 때까지 기다린다 }
  for I := 1 to 120 do
  begin
    if not OldInstalled then
    begin
      Sleep(1500);
      Result := True;
      Exit;
    end;
    Sleep(500);
  end;
end;

{ 이전 설치 폴더. 설치를 시작할 때 한 번 읽어 둔다 (설치하면 같은 레지스트리 키가 새 위치로 바뀐다) }
var
  PrevDir: String;

{********************************************************************************
  설치를 시작할 때 Inno Setup이 호출한다. 이미 설치된 폴더를 PrevDir에 읽어 둔다.
  반환: 항상 True (설치 계속)
********************************************************************************}
function InitializeSetup: Boolean;
begin
  if not RegQueryStringValue(HKLM64, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#AppGuid}_is1', 'Inno Setup: App Path', PrevDir) then
    PrevDir := '';
  Result := True;
end;

{****************************************************************
  기본 설치 폴더를 정한다. [Setup]의 DefaultDirName에서 호출한다.
  Param: Inno Setup이 넘기는 값 (쓰지 않음)
  반환: 설치 폴더 경로
****************************************************************}
function DefaultDir(Param: String): String;
begin
  if (PrevDir <> '') and (CompareText(ExtractFileName(PrevDir), '{#PrevDirName}') <> 0) then
    Result := PrevDir
  else
    Result := ExpandConstant('{autopf}\{#AppName}');
end;

{********************************************************************************************************************************
  알림 영역 아이콘을 종료한다. 파일이 없으면 아무것도 하지 않는다.
  실행 중인 아이콘과 서비스를 끝낸다. 파일을 바꾸거나 지우려면 먼저 필요하다. 다른 로그인 세션에 남은 아이콘은 taskkill로 끝낸다.
  Dir: 설치 폴더. 비어 있어도 된다
  Name: 확장자를 뺀 프로그램 이름
  반환: 없음
********************************************************************************************************************************}
procedure CloseTray(Dir, Name: String);
var
  Code: Integer;
begin
  if (Dir <> '') and FileExists(Dir + '\' + Name + '.exe') then
  begin
    Exec(Dir + '\' + Name + '.exe', '--exit', '', SW_HIDE, ewWaitUntilTerminated, Code);
    Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM ' + Name + '.exe', '', SW_HIDE, ewWaitUntilTerminated, Code);
  end;
end;

{********************************************************
  서비스 프로그램을 --stop으로 실행해 서비스를 중지한다.
  Dir: 설치 폴더. 비어 있어도 된다
  Name: 확장자를 뺀 프로그램 이름
  반환: 중지했거나 프로그램이 없으면 True, 실패하면 False
********************************************************}
function StopService(Dir, Name: String): Boolean;
var
  Code: Integer;
begin
  Result := (Dir = '') or not FileExists(Dir + '\' + Name + '.exe');
  if not Result then
    Result := Exec(Dir + '\' + Name + '.exe', '--stop', '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
end;

{************************************************************************************
  PrevDir에 남은 PrevId 프로그램 파일과 시작 메뉴 항목을 지운다.
  새 서비스가 실행된 뒤에만 호출한다. 이전 버전이 설치한 파일만 이름을 지정해 지운다.
  반환: 없음
************************************************************************************}
procedure RemovePrev;
var
  App: String;
begin
  if PrevDir = '' then Exit;
  App := ExpandConstant('{app}');
  if not FileExists(PrevDir + '\{#PrevId}.exe') then Exit;
  DeleteFile(PrevDir + '\{#PrevId}.exe');
  DeleteFile(PrevDir + '\{#PrevTray}.exe');
  if CompareText(PrevDir, App) <> 0 then
  begin
    DeleteFile(PrevDir + '\README.md');
    DeleteFile(PrevDir + '\LICENSE.txt');
    DeleteFile(PrevDir + '\THIRD-PARTY-NOTICES.txt');
    DeleteFile(PrevDir + '\unins000.exe');
    DeleteFile(PrevDir + '\unins000.dat');
    DeleteFile(PrevDir + '\unins000.msg');
    RemoveDir(PrevDir);
  end;
  DelTree(ExpandConstant('{commonprograms}\{#PrevId}'), True, True, True);
end;

{*********************************************************************************
  제거 단계가 바뀔 때 Inno Setup이 호출한다. 파일을 지우기 전에 아이콘을 종료한다.
  CurUninstallStep: 현재 제거 단계
  반환: 없음
*********************************************************************************}
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then CloseTray(ExpandConstant('{app}'), '{#TrayId}');
end;

{********************************************************************************
  파일을 복사하기 전에 Inno Setup이 호출한다. 실행 중인 아이콘과 서비스를 끝낸다.
  NeedsRestart: 다시 시작이 필요한지 알리는 값 (바꾸지 않음)
  반환: 빈 문자열이면 설치 계속, 아니면 설치를 중단하고 보여 줄 이유
********************************************************************************}
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code: Integer;
begin
  Result := '';
  if OldInstalled then
  begin
    if SuppressibleMsgBox(CustomMessage('OldFound'), mbConfirmation, MB_YESNO, IDNO) <> IDYES then
      Result := CustomMessage('OldKept')
    else if not RemoveOld then
      Result := CustomMessage('OldKept');
    if Result <> '' then Exit;
  end;
  CloseTray(PrevDir, '{#PrevTray}');
  CloseTray(ExpandConstant('{app}'), '{#TrayId}');
  if not StopService(PrevDir, '{#PrevId}') or not StopService(ExpandConstant('{app}'), '{#AppId2}') then
    Result := CustomMessage('StopFail');
end;

{****************************************************************************************
  설치 단계가 바뀔 때 Inno Setup이 호출한다. 파일을 복사한 뒤 서비스를 등록하고 시작한다.
  CurStep: 현재 설치 단계
  반환: 없음
****************************************************************************************}
procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
begin
  if CurStep = ssPostInstall then
  begin
    WizardForm.StatusLabel.Caption := CustomMessage('SvcStep');
    if not Exec(ExpandConstant('{app}\{#AppId2}.exe'), '--install', '', SW_HIDE, ewWaitUntilTerminated, Code) or (Code <> 0) then
      SuppressibleMsgBox(FmtMessage(CustomMessage('SvcFail'), [IntToStr(Code)]), mbError, MB_OK, IDOK)
    else
      RemovePrev;
  end;
end;
