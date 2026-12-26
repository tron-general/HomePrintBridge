// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*********************************************************************************************************
 파일: src/main.cpp
 기능: 프로그램의 시작점. 서비스 등록과 제거, 방화벽 규칙, 서비스 실행을 처리하고
       명령줄 옵션에 따라 작업 프로세스나 콘솔 모드로도 동작한다.
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-25  --debug-devices: 기기 목록 파일의 권한을 확인하는 테스트용 옵션 (디버그 빌드에만 있음)
*********************************************************************************************************/
#include "server.h"

#include <aclapi.h>
#include <sddl.h>
#include <shellapi.h>

#include <algorithm>
#include <iostream>
#include <thread>

#include "control.h"
#include "datadir.h"
#include "devices.h"
#include "render.h"
#include "upgrade.h"

static const wchar_t* kDisplay = WIDEN(PRODUCT_NAME);
static const wchar_t* kDescription = L"Windows 프린터를 공유하여 iPhone, iPad, Mac(AirPrint 호환)과 Android에서 인쇄할 수 있게 합니다.";

static SERVICE_STATUS_HANDLE g_ssh;

/********************************************
 서비스의 현재 상태를 Windows에 알린다.
 @param st 상태 (SERVICE_RUNNING 등)
 @param err 중지할 때의 오류 코드. 정상이면 0
 @return 없음
********************************************/
static void SetState(DWORD st, DWORD err = 0) {
    SERVICE_STATUS s{SERVICE_WIN32_OWN_PROCESS, st, 0, err, 0, 0, 0};
    if (st == SERVICE_RUNNING) s.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
    if (st == SERVICE_START_PENDING || st == SERVICE_STOP_PENDING) { s.dwWaitHint = 20000; s.dwCheckPoint = 1; }
    SetServiceStatus(g_ssh, &s);
}
/*******************************************************************************************
 서비스 제어 요청(중지, 시스템 종료, 로그인 변경, 켜기/끄기)을 처리한다. Windows가 호출한다.
 @param c 제어 코드. 켜기/끄기는 kControlOn, kControlOff. 나머지 인자는 쓰지 않는다
 @return 처리했으면 NO_ERROR, 모르는 코드면 ERROR_CALL_NOT_IMPLEMENTED
*******************************************************************************************/
static DWORD WINAPI Handler(DWORD c, DWORD, LPVOID, LPVOID) {
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) { SetState(SERVICE_STOP_PENDING); SetEvent(g_stopEvent); }
    else if (c == SERVICE_CONTROL_SESSIONCHANGE) ServerRefresh();
    else if (c == kControlOff || c == kControlOn) ServerEnable(c == kControlOn);
    else if (c != SERVICE_CONTROL_INTERROGATE) return ERROR_CALL_NOT_IMPLEMENTED;
    return NO_ERROR;
}

/******************************************************************************
 오류를 Windows 이벤트 로그에 남긴다.
 로그 폴더를 쓸 수 없을 때의 오류는 Windows 이벤트 로그(응용 프로그램)에 남긴다
 @param msg 남길 내용
 @return 없음
******************************************************************************/
static void EventError(const std::wstring& msg) {
    HANDLE h = RegisterEventSourceW(nullptr, kService);
    if (!h) return;
    LPCWSTR s[1] = {msg.c_str()};
    ReportEventW(h, EVENTLOG_ERROR_TYPE, 0, 1, nullptr, 1, 0, s, nullptr);
    DeregisterEventSource(h);
}

/**************************************************************************************************************************
 서비스의 본체. 데이터 폴더와 설정을 준비하고 서버를 실행한 뒤 중지 요청을 기다린다. Windows가 호출하며 인자는 쓰지 않는다.
 @return 없음. 실패한 이유는 서비스 상태의 오류 코드로 알린다
**************************************************************************************************************************/
static void WINAPI ServiceMain(DWORD, LPWSTR*) {
    g_isService = true;
    g_ssh = RegisterServiceCtrlHandlerExW(kService, Handler, nullptr);
    if (!g_ssh) return;
    SetState(SERVICE_START_PENDING);
    Config c; c.dir = DataDir();
    std::wstring note;
    if (DWORD e = PrepareDataDir(c.dir, note)) {        // 안전하지 않은 폴더로는 시작하지 않는다
        EventError(L"데이터 폴더를 안전하게 준비하지 못해 시작하지 않습니다 (오류 " + std::to_wstring(e) + L"): " + c.dir);
        SetState(SERVICE_STOPPED, e);
        return;
    }
    LogOpen(c.dir + L"\\" WIDEN(PRODUCT_ID) L".log", false);
    if (!note.empty()) Log("관리자가 만들지 않은 항목을 격리했습니다: %s", ToUtf8(note).c_str());
    c.Load(c.dir + L"\\config.ini");
    Log("서비스 시작 (버전 " APP_VERSION ")");
    if (!ServerStart(c)) { SetState(SERVICE_STOPPED, ERROR_SERVICE_NOT_ACTIVE); return; }
    SetState(SERVICE_RUNNING);
    WaitForSingleObject(g_stopEvent, INFINITE);
    ServerStop();
    Log("서비스 중지");
    SetState(SERVICE_STOPPED);
}

// ---------------------------------------------------------------- 설치/제거
/*************************************************************************
 netsh 명령을 창 없이 실행하고 최대 30초 기다린다. 결과는 확인하지 않는다.
 @param args netsh에 넘길 인자
 @return 없음
*************************************************************************/
static void Netsh(const std::wstring& args) {
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = std::wstring(sys) + L"\\netsh.exe", cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return;
    WaitForSingleObject(pi.hProcess, 30000);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
}
/*******************************************************************************************
 이 프로그램의 방화벽 규칙을 지우고 필요하면 다시 만든다. 관리자 권한이 필요하다.
 @param add true면 같은 서브넷에서 오는 연결을 허용하는 규칙을 만들고, false면 지우기만 한다
 @return 없음
*******************************************************************************************/
static void Firewall(bool add) {
    for (auto* id : {WIDEN(PRODUCT_ID), WIDEN(OLD_ID)}) for (auto* k : {L" (IPP)", L" (mDNS)"})
        Netsh(std::wstring(L"advfirewall firewall delete rule name=\"") + id + k + L"\"");
    if (!add) return;
    std::wstring p = L" dir=in action=allow profile=any remoteip=localsubnet program=\"" + ExePath() + L"\"";
    Netsh(L"advfirewall firewall add rule name=\"" WIDEN(PRODUCT_ID) L" (IPP)\" protocol=TCP" + p);
    Netsh(L"advfirewall firewall add rule name=\"" WIDEN(PRODUCT_ID) L" (mDNS)\" protocol=UDP localport=5353" + p);
}
/***********************************************************************************************
 마지막 Windows 오류를 표준 오류에 출력한다. 실패한 API 바로 다음에 return Err(...) 형태로 쓴다.
 @param what 실패한 단계의 이름
 @return 오류 코드. 0이면 1로 바꿔 돌려준다
***********************************************************************************************/
static int Err(const wchar_t* what) {
    DWORD e = GetLastError();
    fwprintf(stderr, L"%s failed: %lu\n", what, e);
    return e ? (int)e : 1;
}
/****************************************************************
 서비스를 중지하고 끝날 때까지 최대 30초 기다린다.
 @param s 서비스 핸들. 중지와 상태 조회 권한이 필요하다
 @return 중지되었으면 true. 시간이 지났거나 조회하지 못하면 false
****************************************************************/
static bool StopAndWait(SC_HANDLE s) {
    SERVICE_STATUS_PROCESS st{}; DWORD n;
    ControlService(s, SERVICE_CONTROL_STOP, (SERVICE_STATUS*)&st);
    for (int i = 0; i < 120; ++i) {
        if (!QueryServiceStatusEx(s, SC_STATUS_PROCESS_INFO, (BYTE*)&st, sizeof st, &n)) return false;
        if (st.dwCurrentState == SERVICE_STOPPED) return true;
        Sleep(250);
    }
    return false;
}
/*********************************************************************************************
 서비스의 접근 권한을 정한다.
 로그인한 사용자(IU)에게는 조회와 사용자 정의 제어(켜기/끄기)만 허용한다.
 설정 변경(DC), DACL/소유자 변경(WD, WO)은 LocalSystem 권한 획득과 같으므로 관리자에게만 준다.
 @param s 서비스 핸들. WRITE_DAC 권한이 필요하다
 @return 성공하면 true. 실패하면 이유는 GetLastError()
*********************************************************************************************/
static bool SetServiceAccess(SC_HANDLE s) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCCRRC;;;IU)(A;;CCLCRC;;;SU)",
            SDDL_REVISION_1, &sd, nullptr)) return false;
    BOOL ok = SetServiceObjectSecurity(s, DACL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    return ok;
}
/*****************************************************************************************************************
 --install: 서비스를 등록하고 시작한다. 데이터 폴더, 기본 설정 파일, 방화벽 규칙도 만든다. 관리자 권한이 필요하다.
 @return 0이면 성공, 아니면 Windows 오류 코드 (설치 프로그램이 화면에 표시한다)
*****************************************************************************************************************/
static int Install() {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!m) return Err(L"OpenSCManager (run as administrator)");
    // 이름을 바꾸기 전 버전이 있으면 멈추고, 설정을 옮긴 뒤 지운다. 두 서비스가 함께 등록된 상태로는 진행하지 않는다.
    auto step = [](DWORD e, const wchar_t* what) { SetLastError(e); return e ? Err(what) : 0; };
    if (int e = step(StopOldService(m), L"Stop old service")) return e;
    const std::wstring dir = DataDir(), oldDir = dir.substr(0, dir.rfind(L'\\') + 1) + WIDEN(OLD_ID);
    std::wstring note;
    if (int e = step(PrepareDataDir(dir, note), L"PrepareDataDir")) return e;
    if (!note.empty()) fwprintf(stderr, L"quarantined: %s\n", note.c_str());
    std::wstring skipped;
    if (int e = step(MigrateData(oldDir, dir, skipped), L"MigrateData")) return e;
    if (!skipped.empty()) {     // exclude로 막아 둔 프린터가 다시 공유될 수 있으므로 반드시 알린다
        fwprintf(stderr, L"settings not migrated (writable by other users): %s\n", skipped.c_str());
        LogOpen(dir + L"\\" WIDEN(PRODUCT_ID) L".log", false);
        Log("이전 설정을 옮기지 않아 기본값을 사용합니다. 다른 사용자가 바꿀 수 있던 항목: %s", ToUtf8(skipped).c_str());
        EventError(L"이전 버전의 설정을 옮기지 않아 기본값을 사용합니다. 공유하지 않을 프린터(exclude)를 다시 확인하세요. 다른 사용자가 바꿀 수 있던 항목: " + skipped);
    }
    if (int e = step(DeleteOldService(m), L"Delete old service")) return e;

    std::wstring path = L"\"" + ExePath() + L"\" --service";
    SC_HANDLE s = OpenServiceW(m, kService, SERVICE_ALL_ACCESS);
    if (s) {        // 업그레이드 또는 같은 이름의 이전 서비스 교체
        if (!StopAndWait(s)) return Err(L"Stop existing service");
        if (!ChangeServiceConfigW(s, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, path.c_str(),
                                  nullptr, nullptr, L"", L"LocalSystem", L"", kDisplay)) return Err(L"ChangeServiceConfig");
    } else {
        s = CreateServiceW(m, kService, kDisplay, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                           SERVICE_ERROR_NORMAL, path.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
        if (!s) return Err(L"CreateService");
    }
    if (!SetServiceAccess(s)) return Err(L"SetServiceObjectSecurity");
    SERVICE_DESCRIPTIONW d{(LPWSTR)kDescription};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &d);
    SC_ACTION act[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 10000}, {SC_ACTION_RESTART, 60000}};
    SERVICE_FAILURE_ACTIONSW fa{86400, nullptr, nullptr, 3, act};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);

    const std::wstring ini = dir + L"\\config.ini";
    HANDLE f = CreateFileW(ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        static const char text[] =
            "\xEF\xBB\xBF# " PRODUCT_NAME " 설정 (UTF-8). 수정 후 " PRODUCT_ID " 서비스를 다시 시작하세요.\r\n\r\n"
            "# IPP 포트\r\nport=631\r\n\r\n"
            "# 렌더링 해상도 상한. 600으로 올리면 더 선명하지만 느려집니다.\r\nmax_dpi=300\r\n\r\n"
            "# 문서 최대 크기(MB)\r\nmax_job_mb=500\r\n\r\n"
            "# 공유할 프린터만 지정 (여러 대는 | 로 구분). 비우면 PDF/팩스/OneNote를 뺀 모든 프린터를 공유합니다.\r\ninclude=\r\n\r\n"
            "# 공유하지 않을 프린터\r\nexclude=\r\n";
        DWORD w; WriteFile(f, text, sizeof text - 1, &w, nullptr);
        CloseHandle(f);
    }
    Firewall(true);
    if (!StartServiceW(s, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) return Err(L"StartService");
    for (int i = 0; i < 80; ++i) {
        SERVICE_STATUS st{}; QueryServiceStatus(s, &st);
        if (st.dwCurrentState == SERVICE_RUNNING) { RemoveOldData(oldDir); wprintf(WIDEN(PRODUCT_ID) L" service is running.\n"); return 0; }
        if (st.dwCurrentState == SERVICE_STOPPED) return st.dwWin32ExitCode ? (int)st.dwWin32ExitCode : 1;
        Sleep(250);
    }
    return ERROR_SERVICE_REQUEST_TIMEOUT;
}
/**************************************************************************************
 --stop, --uninstall: 서비스를 중지하고 필요하면 등록도 지운다. 관리자 권한이 필요하다.
 @param uninstall true면 서비스 등록과 방화벽 규칙까지 지우고, false면 중지만 한다
 @return 0이면 성공(서비스가 없는 경우 포함), 아니면 오류 코드
**************************************************************************************/
static int Remove(bool uninstall) {
    SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!m) return Err(L"OpenSCManager");
    SC_HANDLE s = OpenServiceW(m, kService, SERVICE_ALL_ACCESS);
    if (!s && GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) return Err(L"OpenService");
    if (s) {
        bool stopped = StopAndWait(s);
        if (!uninstall) return stopped ? 0 : 1;
        if (!DeleteService(s)) return Err(L"DeleteService");
        CloseServiceHandle(s);
    }
    if (uninstall) Firewall(false);
    return 0;
}

/*****************************************************************************************************
 --console로 실행했을 때 Ctrl+C나 창 닫기를 받아 서버를 끝낸다. Windows가 호출하며 인자는 쓰지 않는다.
 @return 항상 TRUE (처리했음)
*****************************************************************************************************/
static BOOL WINAPI CtrlC(DWORD) { SetEvent(g_stopEvent); return TRUE; }

/***************************************************************************************************************
 프로그램의 시작점. 첫 인자에 따라 서비스, 설치, 작업 프로세스 등으로 동작한다. 인자가 없으면 사용법을 출력한다.
 @param argc 인자 수
 @param argv 명령줄 인자. argv[1]이 동작을 정한다
 @return 0이면 성공, 아니면 동작별 오류 코드
***************************************************************************************************************/
int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    std::wstring a = argc > 1 ? argv[1] : L"";
    if (a == L"--worker-enum") return WorkerEnum();
    if (a == L"--worker-print") return WorkerPrint(argc, argv);
    if (a == L"--render") return RenderProcess(argc, argv);
    if (a == L"--install") return Install();
    if (a == L"--uninstall") return Remove(true);
    if (a == L"--stop") return Remove(false);
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (a == L"--service") {
        SERVICE_TABLE_ENTRYW t[] = {{(LPWSTR)kService, ServiceMain}, {nullptr, nullptr}};
        return StartServiceCtrlDispatcherW(t) ? 0 : (int)GetLastError();
    }
    Config c;
    if (a == L"--status") {
        c.Load(DataDir() + L"\\config.ini");
        std::wstring u = L"http://localhost:" + std::to_wstring(c.port) + L"/";
        return (INT_PTR)ShellExecuteW(nullptr, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32 ? 0 : 1;
    }
#ifdef _DEBUG
    if (a == L"--debug-datadir" && argc > 2) {      // 테스트용: 폴더 준비만 실행. "me"를 붙이면 현재 사용자를 관리자처럼 취급
        g_dataDirTestOwner = argc > 3 && !wcscmp(argv[3], L"me");
        std::wstring note; const DWORD e = PrepareDataDir(argv[2], note);
        wprintf(L"%lu %d\n", e, (int)!note.empty());
        return (int)e;
    }
    if (a == L"--debug-devices" && argc > 2) {      // 테스트용: 서비스와 같은 권한으로 기기 목록을 쓴 뒤, 다음 시작 때 격리되는지 확인
        const std::wstring f = std::wstring(argv[2]) + L"\\devices.ini"; std::wstring note;
        g_isService = g_dataDirTestOwner = true;
        const std::string e = ChangeDevices(f, [](DeviceList& l) { return AddDevice(l, {"10.0.0.1", "AA:00:00:00:00:01"}, true, "") ? "" : "full"; });
        const DWORD r = PrepareDataDir(argv[2], note);
        printf("%s %lu %d\n", e.empty() ? "saved" : e.c_str(), r, (int)!note.empty());
        return 0;
    }
    if (a == L"--debug-sandbox") return DebugSandbox(argc, argv);
    if (a == L"--debug-papermax" && argc > 3) {     // 테스트용: 너비 높이 (0.01mm)
        printf("%s\n", PaperMax({{_wtoi(argv[2]), _wtoi(argv[3])}}));
        return 0;
    }
    if (a == L"--debug-migrate" && argc > 3) {      // 테스트용: 이전 버전의 데이터 옮기기
        g_dataDirTestOwner = true;
        std::wstring note; DWORD e = PrepareDataDir(argv[3], note);
        std::wstring skipped;
        if (!e) e = MigrateData(argv[2], argv[3], skipped);
        if (!skipped.empty()) printf("SKIPPED\n");
        if (!e) RemoveOldData(argv[2]);
        return (int)e;
    }
#endif
    if (a == L"--console" && argc > 2) {    // 개발/진단용: --console <작업폴더> [인쇄 결과 저장 폴더]
        SetConsoleOutputCP(CP_UTF8);
        c.dir = argv[2];
        if (argc > 3) c.outDir = argv[3];
        c.Load(c.dir + L"\\config.ini");
        LogOpen(c.dir + L"\\" WIDEN(PRODUCT_ID) L".log", true);
        SetConsoleCtrlHandler(CtrlC, TRUE);
        if (!ServerStart(c)) return 1;
        std::thread([] {    // 콘솔에서 on / off 를 입력해 켜고 끌 수 있다
            for (std::string l; std::getline(std::cin, l);) {
                l = Lower(Trim(l));
                if (l == "on" || l == "off") ServerEnable(l == "on");
            }
        }).detach();
        WaitForSingleObject(g_stopEvent, INFINITE);
        ServerStop();
        return 0;
    }
    wprintf(WIDEN(PRODUCT_NAME) L" " WIDEN(APP_VERSION) L"\n"
            L"  --install     register and start the service (administrator)\n"
            L"  --uninstall   stop and remove the service (administrator)\n"
            L"  --stop        stop the service (administrator)\n"
            L"  --status      open the status page\n"
            L"  --console <dir>  run in this console, config/log in <dir>\n");
    return a.empty() ? 0 : 1;
}
