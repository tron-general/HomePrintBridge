// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*******************************************************************************************************************
 파일: tray/tray.cpp
 기능: 알림 영역 아이콘 프로그램.
       알림 영역 아이콘과 켜기/끄기 창. 로그인한 사용자 권한으로만 실행되며 관리자 권한이 필요 없다.
       켜기/끄기는 서비스 제어 코드로 전달하고, 화면은 서비스가 기록한 실제 상태(status.txt)를 확인한 뒤에만 바꾼다.
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-26  프린터 목록의 각 줄에 '설정' 단추 추가 (DrawPrinter(), ListProc())
                    Read(): 프린터 설정에 필요한 서비스 프로세스 ID를 함께 읽음
                    '기기 목록' 단추와 메뉴 추가
                    Notify(), CheckDevices(), Badge(): 허용을 기다리는 기기를 Windows 알림과 아이콘으로 알림
*******************************************************************************************************************/
#include <winsock2.h>
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <objidl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace Gdiplus { using std::max; using std::min; }
#include <gdiplus.h>

#include "../src/control.h"
#include "devices.h"
#include "pipe.h"
#include "settings.h"

namespace {
const wchar_t* const kClass = WIDEN(PRODUCT_ID) L"TrayWindow";
constexpr UINT WM_TRAY = WM_APP + 1, WM_RESULT = WM_APP + 2;
constexpr UINT_PTR kTimer = 1;
enum { IdSwitch = 100, IdStart, IdOpen, IdToggle, IdExit, IdSource, IdList, IdDevices };
const bool kHasSource = sizeof(PRODUCT_SOURCE_URL) > 1;

/*****************************************************************************************************************************
 화면에 표시할 서비스 상태. Stopped: 서비스 중지, Missing: 설치되지 않음, OldVersion: 상태 파일이 실행 중인 서비스와 맞지 않음
*****************************************************************************************************************************/
enum class St { On, Off, Starting, Stopping, Error, Stopped, Missing, OldVersion };
/*************************************************************************************
 한 시점의 서비스 상태. Read()로 만들고, 앞의 것과 비교해 달라졌을 때만 화면을 바꾼다.
*************************************************************************************/
struct Snapshot {
    St st = St::Missing;
    std::wstring error;
    bool searched = false;
    std::vector<std::pair<std::wstring, bool>> printers;    // 표시 이름, 기본 프린터인지
    int asks = -1;                                          // 허용을 기다리는 기기가 바뀔 때마다 달라지는 번호
    DWORD pid = 0;                                          // 서비스의 프로세스 ID (프린터 설정에 필요)
    /****************************
     모든 멤버가 같은지 비교한다.
     @return 같으면 true
    ****************************/
    bool operator==(const Snapshot&) const = default;
};
/*********************************************************************************
 켜기/끄기 요청의 결과. 실패하면 message에 이유가 있다. WM_RESULT로 창에 전달한다.
*********************************************************************************/
struct Result { bool ok; std::wstring message; };

HINSTANCE g_inst;
HWND g_wnd, g_switch, g_list, g_start, g_source, g_devices;
UINT g_msgTaskbar, g_msgShow, g_msgExit;
Snapshot g_now;
std::vector<DeviceRow> g_waiting;   // 허용을 기다리는 기기
std::set<int> g_told;               // 이미 알린 대기 항목 번호
std::pair<DWORD, int> g_seen{0, -1};    // g_waiting을 읽은 서비스와 그때의 번호
std::wstring g_failure;             // 마지막 켜기/끄기 실패 이유
bool g_busy = false, g_target = false, g_iconAdded = false;
HFONT g_font, g_fontBig, g_fontSmall;
int g_dpi = 96;
std::wstring g_debugDir;            // 디버그 빌드 전용: 서비스 없이 화면 시험

/*************************************************
 96dpi 기준 크기를 현재 화면 배율의 픽셀로 바꾼다.
 @param v 96dpi 기준 크기
 @return 픽셀 수
*************************************************/
int Px(int v) { return MulDiv(v, g_dpi, 96); }

/***************************************************
 서비스가 상태를 기록하는 폴더를 구한다.
 @return 폴더 경로. --debug-dir을 지정했으면 그 폴더
***************************************************/
std::wstring DataDir() {
    if (!g_debugDir.empty()) return g_debugDir;
    PWSTR p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r + L"\\" + kService;
}

/*****************************************************************************************
 서비스를 열고 범위를 벗어나면 닫는다. 만든 뒤 s가 nullptr이면 실패이며 err에 이유가 있다.
*****************************************************************************************/
struct Service {
    SC_HANDLE m = nullptr, s = nullptr; DWORD err = 0;
    /*************************************
     서비스를 연다.
     @param access 필요한 서비스 접근 권한
    *************************************/
    explicit Service(DWORD access) {
        m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (m) s = OpenServiceW(m, kService, access);
        if (!s) err = GetLastError();
    }
    /*********************
     열었던 핸들을 닫는다.
    *********************/
    ~Service() { if (s) CloseServiceHandle(s); if (m) CloseServiceHandle(m); }
};

/*********************************************************
 서비스 상태와 status.txt를 읽는다.
 @return 현재 상태. 서비스를 조회할 수 없으면 st가 Missing
*********************************************************/
Snapshot Read() {
    Snapshot r; DWORD pid = 0;
    if (g_debugDir.empty()) {
        Service sv(SERVICE_QUERY_STATUS);
        SERVICE_STATUS_PROCESS sp{}; DWORD n;
        if (!sv.s || !QueryServiceStatusEx(sv.s, SC_STATUS_PROCESS_INFO, (BYTE*)&sp, sizeof sp, &n)) return r;
        if (sp.dwCurrentState == SERVICE_START_PENDING) { r.st = St::Starting; return r; }
        if (sp.dwCurrentState != SERVICE_RUNNING) { r.st = St::Stopped; return r; }
        pid = sp.dwProcessId;
    }
    std::string text;
    HANDLE f = CreateFileW((DataDir() + L"\\status.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char b[4096]; DWORD n;
        while (text.size() < 262144 && ReadFile(f, b, sizeof b, &n, nullptr) && n) text.append(b, n);
        CloseHandle(f);
    } else if (!g_debugDir.empty()) { r.st = St::Stopped; return r; }
    std::string state; DWORD filePid = 0;
    for (size_t a = 0, e; (e = text.find('\n', a)) != text.npos; a = e + 1) {
        std::string l = text.substr(a, e - a); size_t q = l.find('=');
        if (q == l.npos) continue;
        std::string k = l.substr(0, q), v = l.substr(q + 1);
        if (k == "pid") filePid = strtoul(v.c_str(), nullptr, 10);
        else if (k == "state") state = v;
        else if (k == "error") r.error = Wide(v);
        else if (k == "asks") r.asks = atoi(v.c_str());
        else if (k == "searched") r.searched = v == "1";
        else if (k == "printer") {
            size_t t = v.find('\t');
            r.printers.push_back({Wide(v.substr(0, t)), t != v.npos});
        }
    }
    if (pid && filePid != pid) { r = {}; r.st = St::OldVersion; return r; }    // 상태를 기록하지 않는 이전 버전이거나 막 시작함
    r.pid = filePid;
    r.st = state == "on" ? St::On : state == "off" ? St::Off : state == "error" ? St::Error : state == "stopping" ? St::Stopping : St::Starting;
    return r;
}

/********************************************************************
 서비스에 켜기나 끄기를 요청한다. 실제로 바뀔 때까지 기다리지 않는다.
 @param on true면 켜기, false면 끄기
 @return 0이면 요청을 전달함, 아니면 Windows 오류 코드
********************************************************************/
DWORD SendControl(bool on) {
#ifdef _DEBUG
    if (!g_debugDir.empty()) {
        HANDLE f = CreateFileW((g_debugDir + L"\\control.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD n; WriteFile(f, on ? "on" : "off", on ? 2 : 3, &n, nullptr); CloseHandle(f);
        return 0;
    }
#endif
    Service sv(SERVICE_USER_DEFINED_CONTROL);
    if (!sv.s) return sv.err;
    SERVICE_STATUS st;
    return ControlService(sv.s, on ? kControlOn : kControlOff, &st) ? 0 : GetLastError();
}

/***************************************************************
 켜기/끄기를 별도 스레드에서 처리하고 결과를 WM_RESULT로 알린다.
 요청을 보내고 실제 상태가 바뀔 때까지 최대 10초 확인한다
 @param w 결과를 받을 창. 받은 쪽에서 Result를 지워야 한다
 @param on true면 켜기, false면 끄기
 @return 없음
***************************************************************/
void ToggleThread(HWND w, bool on) {
    auto* r = new Result{false, L""};
    DWORD e = SendControl(on);
    if (e == ERROR_ACCESS_DENIED) r->message = L"켜고 끌 권한이 없습니다. 최신 설치 파일로 다시 설치해 주세요.";
    else if (e == ERROR_SERVICE_NOT_ACTIVE || e == ERROR_SERVICE_CANNOT_ACCEPT_CTRL) r->message = L"서비스가 실행 중이 아닙니다.";
    else if (e == ERROR_CALL_NOT_IMPLEMENTED || e == ERROR_INVALID_SERVICE_CONTROL) r->message = L"설치된 서비스가 이전 버전입니다. 최신 설치 파일로 다시 설치해 주세요.";
    else if (e == ERROR_SERVICE_DOES_NOT_EXIST) r->message = WIDEN(PRODUCT_NAME) L" 서비스가 설치되어 있지 않습니다.";
    else if (e) r->message = L"요청하지 못했습니다. (오류 " + std::to_wstring(e) + L")";
    else {
        for (int i = 0; i < 50 && !r->ok; ++i) {
            Sleep(200);
            Snapshot s = Read();
            r->ok = s.st == (on ? St::On : St::Off);
            if (on && s.st == St::Error) { r->message = s.error; break; }
        }
        if (!r->ok && r->message.empty()) r->message = on ? L"10초 안에 켜지지 않았습니다." : L"10초 안에 꺼지지 않았습니다.";
    }
    if (!PostMessageW(w, WM_RESULT, 0, (LPARAM)r)) delete r;
}

/***************************************************************
 현재 상태를 나타내는 큰 제목을 구한다. 창과 아이콘 설명에 쓴다.
 @return 화면에 표시할 문장
***************************************************************/
std::wstring Title() {
    if (g_busy) return g_target ? L"켜는 중..." : L"끄는 중...";
    switch (g_now.st) {
    case St::On: return L"프린터 공유 켜짐";
    case St::Off: return L"프린터 공유 꺼짐";
    case St::Starting: return L"시작하는 중...";
    case St::Stopping: return L"끄는 중...";
    case St::Error: return L"공유가 켜지지 않음";
    case St::Stopped: return L"서비스 중지됨";
    case St::OldVersion: return L"상태를 알 수 없음";
    default: return L"설치되지 않음";
    }
}
/***************************************************
 제목 아래에 보일 설명을 구한다.
 @return 화면에 표시할 문장. 설명이 없으면 빈 문자열
***************************************************/
std::wstring Detail() {
    switch (g_now.st) {
    case St::On: return L"휴대폰에서 아래 프린터로 인쇄할 수 있습니다.";
    case St::Off: return L"휴대폰에 프린터가 보이지 않습니다.";
    case St::Stopped: return L"서비스를 시작해야 켤 수 있습니다.";
    case St::OldVersion: return L"서비스가 준비되지 않았거나 이전 버전입니다.";
    case St::Missing: return L"설치 파일을 다시 실행해 주세요.";
    default: return L"";
    }
}
/***********************************************************************
 스위치를 켜진 모양으로 그릴지 정한다. 처리 중이면 요청한 상태를 따른다.
 @return 켜진 모양이면 true
***********************************************************************/
bool SwitchOn() { return g_busy ? g_target : g_now.st == St::On || g_now.st == St::Error || g_now.st == St::Starting; }
/**************************************************************************
 지금 켜기/끄기를 누를 수 있는지 확인한다.
 @return 누를 수 있으면 true. 처리 중이거나 서비스가 실행 중이 아니면 false
**************************************************************************/
bool CanToggle() { return !g_busy && (g_now.st == St::On || g_now.st == St::Off || g_now.st == St::Error || g_now.st == St::Starting); }

/******************************************************************************************************************
 아이콘 오른쪽 아래에 주황색 점을 그린다. 방해 금지로 알림이 뜨지 않아도 기다리는 기기가 있는 것을 알 수 있게 한다.
 @param ic 원래 아이콘. 성공하면 지운다
 @return 점을 그린 아이콘. 실패하면 원래 아이콘
******************************************************************************************************************/
HICON Badge(HICON ic) {
    using namespace Gdiplus;
    ICONINFO ii{}; BITMAP bm{}; if (!ic || !GetIconInfo(ic, &ii)) return ic;
    GetObjectW(ii.hbmMask, sizeof bm, &bm); if (ii.hbmColor) DeleteObject(ii.hbmColor); DeleteObject(ii.hbmMask);
    const int n = bm.bmWidth; BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), n, -n, 1, 32}; void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr); HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0); if (!dib) { DeleteDC(dc); return ic; }
    HGDIOBJ old = SelectObject(dc, dib); DrawIconEx(dc, 0, 0, ic, n, n, 0, nullptr, DI_NORMAL); GdiFlush();
    HICON r = nullptr;
    {
        Bitmap b(n, n, n * 4, PixelFormat32bppPARGB, (BYTE*)bits); Graphics g(&b); g.SetSmoothingMode(SmoothingModeAntiAlias);
        const REAL d = n * .56f; SolidBrush white(Color(255, 255, 255, 255)), dot(Color(255, 235, 95, 0));
        g.FillEllipse(&white, n - d, n - d, d, d); g.FillEllipse(&dot, n - d * .92f, n - d * .92f, d * .84f, d * .84f); g.Flush(FlushIntentionSync);
        Bitmap c(n, n, PixelFormat32bppARGB); { Graphics h(&c); h.DrawImage(&b, 0, 0, n, n); } c.GetHICON(&r);
    }
    SelectObject(dc, old); DeleteObject(dib); DeleteDC(dc);
    if (!r) return ic;
    DestroyIcon(ic); return r;
}
/***********************************************************************
 알림 영역 아이콘과 설명을 현재 상태로 바꾼다. 아이콘이 없으면 추가한다.
 @return 없음
***********************************************************************/
void UpdateIcon() {
    NOTIFYICONDATAW n{sizeof n};
    n.hWnd = g_wnd; n.uID = 1; n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP; n.uCallbackMessage = WM_TRAY;
    HICON ic = nullptr;
    LoadIconMetric(g_inst, MAKEINTRESOURCEW(g_now.st == St::On ? 1 : 2), LIM_SMALL, &ic);
    if (!g_waiting.empty()) ic = Badge(ic);
    n.hIcon = ic;
    wcsncpy_s(n.szTip, (WIDEN(PRODUCT_NAME) L": " + (g_waiting.empty() ? Title() : L"허용을 기다리는 기기 " + std::to_wstring(g_waiting.size()) + L"대")).c_str(), _TRUNCATE);
    if (!g_iconAdded || !Shell_NotifyIconW(NIM_MODIFY, &n)) {
        g_iconAdded = Shell_NotifyIconW(NIM_ADD, &n);
        n.uVersion = NOTIFYICON_VERSION_4;
        if (g_iconAdded) Shell_NotifyIconW(NIM_SETVERSION, &n);
    }
    if (ic) DestroyIcon(ic);
}

/*********************************************************
 g_now의 내용으로 목록, 단추, 아이콘을 모두 다시 표시한다.
 @return 없음
*********************************************************/
void UpdateView() {
    const LRESULT sel = SendMessageW(g_list, LB_GETCURSEL, 0, 0), top = SendMessageW(g_list, LB_GETTOPINDEX, 0, 0);
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(g_list, LB_RESETCONTENT, 0, 0);
    for (auto& p : g_now.printers) SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)(p.first + (p.second ? L"  (기본)" : L"")).c_str());
    if (g_now.printers.empty() && (g_now.st == St::On || g_now.st == St::Off))
        SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)(g_now.searched ? L"공유할 프린터가 없습니다." : L"프린터를 찾는 중입니다..."));
    SendMessageW(g_list, LB_SETCURSEL, sel, 0); SendMessageW(g_list, LB_SETTOPINDEX, top, 0);
    SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
    SetWindowTextW(g_switch, SwitchOn() ? L"프린터 공유 켜짐, 누르면 끄기" : L"프린터 공유 꺼짐, 누르면 켜기");    // 화면 읽기 프로그램용
    EnableWindow(g_switch, CanToggle());
    SetWindowTextW(g_devices, (L"기기 목록" + (g_waiting.empty() ? L"" : L" (" + std::to_wstring(g_waiting.size()) + L")")).c_str());
    EnableWindow(g_devices, g_now.pid && g_now.asks >= 0);
    ShowWindow(g_start, g_now.st == St::Stopped ? SW_SHOW : SW_HIDE);
    UpdateIcon();
    InvalidateRect(g_wnd, nullptr, TRUE);
}
/***********************************************************************************************************
 새로 기다리는 기기를 Windows 알림으로 알린다. 알림을 누르면 기기 목록 창이 열린다. 항목마다 한 번만 알린다.
 @return 없음
***********************************************************************************************************/
void Notify() {
    const DeviceRow* d = nullptr; int fresh = 0;
    for (auto& r : g_waiting) if (g_told.insert(r.wait).second) { d = &r; ++fresh; }
    if (!d) return;
    if (!g_iconAdded) UpdateIcon();
    NOTIFYICONDATAW n{sizeof n}; n.hWnd = g_wnd; n.uID = 1; n.uFlags = NIF_INFO; n.dwInfoFlags = NIIF_INFO;
    wcsncpy_s(n.szInfoTitle, d->known ? L"이전에 거부한 기기의 인쇄 요청" : L"새 기기의 인쇄 요청", _TRUNCATE);
    std::wstring s = fresh > 1 ? L"기기 " + std::to_wstring(fresh) + L"대가 허용을 기다립니다.\n" : L"";
    if (!d->name.empty()) s += L"이름: " + d->name + L"\n"; else if (!d->claimed.empty()) s += L"기기가 알린 이름: " + d->claimed + L"\n";
    s += L"IP " + d->ip + L", MAC " + Wide(d->mac) + L"\n누르면 허용하거나 거부할 수 있습니다.\n프린터: " + d->printer;
    wcsncpy_s(n.szInfo, s.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &n);
#ifdef _DEBUG
    if (!g_debugDir.empty()) {          // 테스트에서 알림의 횟수와 내용을 확인한다
        HANDLE f = CreateFileW((g_debugDir + L"\\notify.txt").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
        std::replace(s.begin(), s.end(), L'\n', L'|'); const std::string l = Utf8(std::wstring(n.szInfoTitle) + L"|" + s) + "\n"; DWORD w; WriteFile(f, l.data(), (DWORD)l.size(), &w, nullptr); CloseHandle(f);
    }
#endif
}
/*********************************************************************************************
 기다리는 기기가 바뀌었으면 서비스에서 다시 읽고 알린다. 바뀌지 않았으면 서비스에 묻지 않는다.
 @return 화면을 바꿔야 하면 true
*********************************************************************************************/
bool CheckDevices() {
    const std::pair<DWORD, int> at{g_now.pid, g_now.asks};
    if (at == g_seen) return false;
    if (at.first != g_seen.first) g_told.clear();       // 다시 시작한 서비스는 번호를 1부터 쓴다
    std::vector<DeviceRow> rows; bool ask; std::string raw; std::wstring error;
    if (at.first && at.second >= 0 && !FetchDevices(at.first, rows, ask, raw, error)) return false;     // 2초 뒤 다시 읽는다
    g_seen = at;
    std::erase_if(rows, [](auto& r) { return !r.wait; });
    g_waiting = std::move(rows);
    Notify();
    return true;
}
/*********************************************************************
 상태를 다시 읽고 달라졌으면 화면을 바꾼다. 타이머가 2초마다 호출한다.
 @param force true면 달라지지 않았어도 화면을 바꾼다
 @return 없음
*********************************************************************/
void Poll(bool force = false) {
    Snapshot s = Read();
    const bool same = s == g_now;
    if (!same && s.st != g_now.st && !g_busy && s.st != St::Error) g_failure.clear();
    g_now = s;
    const bool waiting = CheckDevices();
    if (!same || waiting || force) UpdateView();
}

/*************************************************************************************************
 현재와 반대 상태로 바꾸도록 요청한다. 스위치나 메뉴를 눌렀을 때 호출하며 결과는 WM_RESULT로 온다.
 @return 없음
*************************************************************************************************/
void Toggle() {
    Poll();
    if (!CanToggle()) return;
    g_target = !SwitchOn(); g_busy = true; g_failure.clear();
    UpdateView();
    std::thread(ToggleThread, g_wnd, g_target).detach();
}
/*******************************************************************
 중지된 서비스를 시작하도록 요청한다. 실패하면 이유를 창에 표시한다.
 @return 없음
*******************************************************************/
void StartService() {       // 서비스 시작은 관리자 권한이 필요하므로 UAC로 확인을 받는다
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring sc = std::wstring(sys) + L"\\sc.exe", arg = std::wstring(L"start ") + kService;
    SHELLEXECUTEINFOW e{sizeof e};
    e.hwnd = g_wnd; e.lpVerb = L"runas"; e.lpFile = sc.c_str(); e.lpParameters = arg.c_str(); e.nShow = SW_HIDE;
    g_failure = ShellExecuteExW(&e) ? L"" : L"서비스를 시작하지 못했습니다. (취소됨 또는 권한 없음)";
    InvalidateRect(g_wnd, nullptr, TRUE);
}

/**********************************************************************************************
 현재 배율에 맞게 글꼴을 만들고 단추와 목록을 배치한다. 창을 만들 때와 배율이 바뀔 때 호출한다.
 @return 없음
**********************************************************************************************/
void Layout() {
    for (HFONT f : {g_font, g_fontBig, g_fontSmall}) if (f) DeleteObject(f);
    auto font = [](int pt, int weight) {
        return CreateFontW(-MulDiv(pt, g_dpi, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Malgun Gothic");
    };
    g_font = font(10, FW_NORMAL); g_fontBig = font(16, FW_SEMIBOLD); g_fontSmall = font(9, FW_NORMAL);
    SetWindowPos(g_switch, nullptr, Px(292), Px(30), Px(52), Px(28), SWP_NOZORDER);
    SetWindowPos(g_list, nullptr, Px(20), Px(130), Px(324), Px(132), SWP_NOZORDER);
    SetWindowPos(g_start, nullptr, Px(20), Px(318), Px(196), Px(32), SWP_NOZORDER);
    if (g_source) {
        SetWindowPos(g_source, nullptr, Px(20), Px(382), Px(324), Px(20), SWP_NOZORDER);
        SendMessageW(g_source, WM_SETFONT, (WPARAM)g_fontSmall, TRUE);
    }
    SendMessageW(g_list, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageW(g_list, LB_SETITEMHEIGHT, 0, Px(30));
    SetWindowPos(g_devices, nullptr, Px(224), Px(318), Px(120), Px(32), SWP_NOZORDER);
    SendMessageW(g_start, WM_SETFONT, (WPARAM)g_font, TRUE); SendMessageW(g_devices, WM_SETFONT, (WPARAM)g_font, TRUE);
}
/*******************************************************************************
 창을 화면 오른쪽 아래에 보이고 앞으로 가져온다. 이미 보이면 위치는 그대로 둔다.
 @return 없음
*******************************************************************************/
void ShowNearTray() {
    Poll(true);
    RECT wa, r; HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(mon, &mi); wa = mi.rcWork;
    if (!IsWindowVisible(g_wnd)) {
        GetWindowRect(g_wnd, &r);
        SetWindowPos(g_wnd, nullptr, wa.right - (r.right - r.left) - Px(12), wa.bottom - (r.bottom - r.top) - Px(12), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
    ShowWindow(g_wnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_wnd);
    if (CanToggle()) SetFocus(g_switch);
}

/*******************************************************************
 창의 제목, 설명, 저작권, 오류 문구를 그린다. WM_PAINT에서 호출한다.
 @param dc 그릴 DC
 @return 없음
*******************************************************************/
void Paint(HDC dc) {
    SetBkMode(dc, TRANSPARENT);
    auto text = [&](const std::wstring& s, HFONT f, COLORREF c, int x, int y, int w, int h, UINT fl) {
        SelectObject(dc, f); SetTextColor(dc, c);
        RECT r{Px(x), Px(y), Px(x + w), Px(y + h)};
        DrawTextW(dc, s.c_str(), -1, &r, fl | DT_NOPREFIX);
    };
    text(Title(), g_fontBig, RGB(25, 25, 25), 20, 24, 264, 34, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    text(Detail(), g_fontSmall, RGB(90, 90, 90), 20, 64, 324, 22, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    text(g_now.st == St::Off ? L"켜면 공유할 프린터" : L"공유 중인 프린터", g_font, RGB(25, 25, 25), 20, 102, 324, 24, DT_SINGLELINE | DT_VCENTER);
    text(WIDEN(PRODUCT_COPYRIGHT) L" · " WIDEN(PRODUCT_LICENSE), g_fontSmall, RGB(110, 110, 110), 20, 362, 324, 20, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    std::wstring err = !g_failure.empty() ? g_failure : g_busy ? L"" : g_now.error;
    text(err, g_fontSmall, RGB(190, 30, 30), 20, 268, 324, 46, DT_WORDBREAK | DT_END_ELLIPSIS);
}
/****************************************************
 켜기/끄기 스위치를 그린다. WM_DRAWITEM에서 호출한다.
 @param d 그릴 영역과 단추 상태
 @return 없음
****************************************************/
void DrawSwitch(const DRAWITEMSTRUCT& d) {
    using namespace Gdiplus;
    int w = d.rcItem.right, h = d.rcItem.bottom;
    FillRect(d.hDC, &d.rcItem, GetSysColorBrush(COLOR_WINDOW));
    Graphics g(d.hDC); g.SetSmoothingMode(SmoothingModeAntiAlias);
    bool on = SwitchOn(), dis = d.itemState & ODS_DISABLED;
    int in = Px(2); REAL x = (REAL)in, y = (REAL)in, ph = (REAL)(h - 2 * in), pw = (REAL)(w - 2 * in);
    GraphicsPath p; p.AddArc(x, y, ph, ph, 90, 180); p.AddArc(x + pw - ph, y, ph, ph, 270, 180); p.CloseFigure();
    SolidBrush b(dis ? Color(255, 190, 195, 200) : on ? Color(255, 0, 110, 220) : Color(255, 135, 140, 146));
    g.FillPath(&b, &p);
    REAL k = ph - 2 * Px(3); SolidBrush white(Color(255, 255, 255, 255));
    g.FillEllipse(&white, on ? x + pw - Px(3) - k : x + Px(3), y + Px(3), k, k);
    if ((d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT)) DrawFocusRect(d.hDC, &d.rcItem);
}
/*******************************************
 목록 한 줄에서 "설정" 단추의 위치를 구한다.
 @param row 줄의 영역
 @return 단추의 영역
*******************************************/
RECT GearRect(const RECT& row) { return {row.right - Px(58), row.top + Px(3), row.right - Px(6), row.bottom - Px(3)}; }
/*********************************************************************
 프린터 목록의 한 줄과 "설정" 단추를 그린다. WM_DRAWITEM에서 호출한다.
 @param d 그릴 영역과 항목 번호
 @return 없음
*********************************************************************/
void DrawPrinter(const DRAWITEMSTRUCT& d) {
    FillRect(d.hDC, &d.rcItem, GetSysColorBrush(COLOR_WINDOW));
    if (d.itemID == (UINT)-1) return;
    std::wstring s((size_t)std::max<LRESULT>(0, SendMessageW(d.hwndItem, LB_GETTEXTLEN, d.itemID, 0)) + 1, 0);
    SendMessageW(d.hwndItem, LB_GETTEXT, d.itemID, (LPARAM)s.data());
    const bool printer = d.itemID < g_now.printers.size();
    RECT t = d.rcItem, b = GearRect(d.rcItem); t.left += Px(6); if (printer) t.right = b.left - Px(6);
    SetBkMode(d.hDC, TRANSPARENT); SelectObject(d.hDC, g_font); SetTextColor(d.hDC, GetSysColor(COLOR_WINDOWTEXT));
    DrawTextW(d.hDC, s.c_str(), -1, &t, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (!printer) return;
    FillRect(d.hDC, &b, GetSysColorBrush(COLOR_BTNFACE)); FrameRect(d.hDC, &b, GetSysColorBrush(COLOR_BTNSHADOW));
    SelectObject(d.hDC, g_fontSmall); SetTextColor(d.hDC, GetSysColor(COLOR_BTNTEXT));
    DrawTextW(d.hDC, L"설정", -1, &b, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    if ((d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT)) DrawFocusRect(d.hDC, &d.rcItem);
}
/**************************************
 목록에서 고른 프린터의 설정 창을 연다.
 @param i 목록에서의 순서
 @return 없음
**************************************/
void Configure(LRESULT i) {
    if (i < 0 || i >= (LRESULT)g_now.printers.size()) return;
    const std::wstring name = g_now.printers[(size_t)i].first;      // 창을 여는 동안 목록이 바뀔 수 있어 복사한다
    OpenPrinterSettings(g_inst, g_wnd, g_now.pid, name);
}
/***********************************************************************************************************
 프린터 목록에서 "설정" 단추를 누르거나 Enter, Space 키를 누른 것을 처리한다. 나머지는 원래 목록이 처리한다.
 @param w 목록 핸들
 @param m 메시지 번호
 @param wp 메시지별 첫 번째 값
 @param lp 메시지별 두 번째 값. 뒤의 두 인자는 쓰지 않는다
 @return 메시지별 처리 결과
***********************************************************************************************************/
LRESULT CALLBACK ListProc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (m == WM_GETDLGCODE && wp == VK_RETURN) return DLGC_WANTALLKEYS;
    if (m == WM_KEYDOWN && (wp == VK_RETURN || wp == VK_SPACE)) { Configure(SendMessageW(w, LB_GETCURSEL, 0, 0)); return 0; }
    if (m == WM_LBUTTONUP) {
        const LRESULT r = DefSubclassProc(w, m, wp, lp), hit = SendMessageW(w, LB_ITEMFROMPOINT, 0, lp); RECT row;
        const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!HIWORD(hit) && SendMessageW(w, LB_GETITEMRECT, LOWORD(hit), (LPARAM)&row) != LB_ERR)
            if (const RECT b = GearRect(row); PtInRect(&b, p)) Configure(LOWORD(hit));
        return r;
    }
    return DefSubclassProc(w, m, wp, lp);
}
/******************************************************************
 아이콘의 오른쪽 단추 메뉴를 보인다. 고른 항목은 WM_COMMAND로 온다.
 @param x 화면 기준 가로 위치
 @param y 화면 기준 세로 위치
 @return 없음
******************************************************************/
void Menu(int x, int y) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IdOpen, L"열기");
    AppendMenuW(m, MF_STRING | (CanToggle() ? 0 : MF_GRAYED), IdToggle, SwitchOn() ? L"프린터 공유 끄기" : L"프린터 공유 켜기");
    AppendMenuW(m, MF_STRING | (g_now.pid && g_now.asks >= 0 ? 0 : MF_GRAYED), IdDevices, L"기기 목록");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IdExit, L"아이콘 종료 (서비스는 계속 실행)");
    SetMenuDefaultItem(m, IdOpen, FALSE);
    SetForegroundWindow(g_wnd);     // 메뉴 밖을 누르면 닫히게 하는 데 필요
    TrackPopupMenuEx(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, g_wnd, nullptr);
    PostMessageW(g_wnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

/*****************************************************************************
 창 메시지를 처리한다. Windows가 호출한다.
 @param w 창 핸들
 @param m 메시지 번호
 @param wp 메시지별 첫 번째 값
 @param lp 메시지별 두 번째 값
 @return 메시지별 처리 결과. 직접 처리하지 않은 메시지는 DefWindowProcW의 결과
*****************************************************************************/
LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == g_msgTaskbar && m) { g_iconAdded = false; UpdateIcon(); return 0; }    // 탐색기가 다시 시작됨
    if (m == g_msgShow && m) { ShowNearTray(); return 0; }
    if (m == g_msgExit && m) { DestroyWindow(w); return 0; }
    switch (m) {
    case WM_CREATE: {
        g_wnd = w; g_dpi = (int)GetDpiForWindow(w);
        g_switch = CreateWindowW(L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, w, (HMENU)IdSwitch, g_inst, nullptr);
        g_list = CreateWindowExW(0, L"LISTBOX", L"공유 중인 프린터", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT, 0, 0, 0, 0, w, (HMENU)IdList, g_inst, nullptr);
        SetWindowSubclass(g_list, ListProc, 1, 0);
        g_start = CreateWindowW(L"BUTTON", L"서비스 시작 (관리자 확인)", WS_CHILD | WS_TABSTOP, 0, 0, 0, 0, w, (HMENU)IdStart, g_inst, nullptr);
        g_devices = CreateWindowW(L"BUTTON", L"기기 목록", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0, w, (HMENU)IdDevices, g_inst, nullptr);
        if (kHasSource) g_source = CreateWindowW(WC_LINK, L"<a>소스 코드</a>", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0, w, (HMENU)IdSource, g_inst, nullptr);
        Button_SetElevationRequiredState(g_start, TRUE);
        Layout();
        SetTimer(w, kTimer, 2000, nullptr);
        return 0;
    }
    case WM_TIMER: Poll(); RefreshDevices(g_now.pid); if (!g_iconAdded) UpdateIcon(); return 0;
    case WM_TRAY:
        if (LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT) ShowNearTray();
        else if (LOWORD(lp) == NIN_BALLOONUSERCLICK) OpenDevices(g_inst, w, g_now.pid);      // 알림을 닫거나 놓친 것은 거부도 허용도 아니다
        else if (LOWORD(lp) == WM_CONTEXTMENU) { Poll(); Menu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp)); }
        return 0;
    case WM_RESULT: {
        auto* r = (Result*)lp;
        g_busy = false; g_failure = r->ok ? L"" : r->message;
        delete r;
        g_now = Read(); UpdateView();
        if (!g_failure.empty()) ShowNearTray();     // 메뉴에서 실패해도 이유가 보이게
        else if (IsWindowVisible(w) && GetForegroundWindow() == w) SetFocus(g_switch);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IdSwitch: case IdToggle: Toggle(); break;
        case IdStart: StartService(); break;
        case IdOpen: ShowNearTray(); break;
        case IdDevices: Poll(); OpenDevices(g_inst, w, g_now.pid); break;
        case IdExit: DestroyWindow(w); break;
        case IDCANCEL: ShowWindow(w, SW_HIDE); break;       // Esc
        }
        return 0;
    case WM_NOTIFY: {
        auto* n = (NMHDR*)lp;
        if (n->idFrom == IdSource && (n->code == NM_CLICK || n->code == NM_RETURN))
            ShellExecuteW(w, L"open", WIDEN(PRODUCT_SOURCE_URL), nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
    }
    case WM_DRAWITEM: if (wp == IdList) DrawPrinter(*(DRAWITEMSTRUCT*)lp); else DrawSwitch(*(DRAWITEMSTRUCT*)lp); return TRUE;
    case WM_MEASUREITEM: ((MEASUREITEMSTRUCT*)lp)->itemHeight = Px(30); return TRUE;
    case WM_CTLCOLORLISTBOX: case WM_CTLCOLORSTATIC: return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_PAINT: { PAINTSTRUCT ps; Paint(BeginPaint(w, &ps)); EndPaint(w, &ps); return 0; }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp); auto* r = (RECT*)lp;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout(); InvalidateRect(w, nullptr, TRUE);
        return 0;
    }
    case WM_CLOSE: ShowWindow(w, SW_HIDE); return 0;        // 창만 닫고 아이콘은 유지
    case WM_DESTROY: {
        NOTIFYICONDATAW n{sizeof n}; n.hWnd = w; n.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &n);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(w, m, wp, lp);
}
}  // namespace

/******************************************************************
 프로그램의 시작점. 이미 실행 중이면 그 창을 보이고 끝낸다.
 옵션: --tray 창을 열지 않고 시작, --exit 실행 중인 아이콘 종료
 @param inst 이 프로그램의 인스턴스 핸들. 나머지 인자는 쓰지 않는다
 @return 0이면 정상 종료, 창을 만들지 못하면 1
******************************************************************/
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    g_inst = inst;
    bool quiet = false, quit = false;
    for (int i = 1; i < __argc; ++i) {
        std::wstring a = __wargv[i];
        quiet |= a == L"--tray"; quit |= a == L"--exit";
#ifdef _DEBUG
        if (a == L"--debug-dir" && i + 1 < __argc) g_debugDir = __wargv[++i];
#endif
    }
    const std::wstring suffix = g_debugDir.empty() ? L"" : L"Debug";
    g_msgTaskbar = RegisterWindowMessageW(L"TaskbarCreated");
    g_msgShow = RegisterWindowMessageW((WIDEN(PRODUCT_ID) L"TrayShow" + suffix).c_str());
    g_msgExit = RegisterWindowMessageW((WIDEN(PRODUCT_ID) L"TrayExit" + suffix).c_str());
    const std::wstring cls = kClass + suffix;
    CreateMutexW(nullptr, FALSE, (L"Local\\" WIDEN(PRODUCT_ID) L"Tray" + suffix).c_str());      // 로그인 세션마다 하나만
    bool running = GetLastError() == ERROR_ALREADY_EXISTS;
    if (quit || running) {
        HWND w = nullptr;
        for (int i = 0; i < 20 && running && !(w = FindWindowW(cls.c_str(), nullptr)); ++i) Sleep(100);
        if (w && quit) {
            PostMessageW(w, g_msgExit, 0, 0);
            for (int i = 0; i < 30 && IsWindow(w); ++i) Sleep(100);
        } else if (w && !quiet) { AllowSetForegroundWindow(ASFW_ANY); PostMessageW(w, g_msgShow, 0, 0); }
        return 0;
    }
    Gdiplus::GdiplusStartupInput gi; ULONG_PTR gt;
    Gdiplus::GdiplusStartup(&gt, &gi, nullptr);
    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_STANDARD_CLASSES | ICC_LINK_CLASS | ICC_LISTVIEW_CLASSES}; InitCommonControlsEx(&ic);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Proc; wc.hInstance = inst; wc.lpszClassName = cls.c_str();
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    LoadIconMetric(inst, MAKEINTRESOURCEW(1), LIM_LARGE, &wc.hIcon); LoadIconMetric(inst, MAKEINTRESOURCEW(1), LIM_SMALL, &wc.hIconSm);
    RegisterClassExW(&wc);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;    // 배경을 지울 때 목록과 단추를 덮지 않게
    HWND w = CreateWindowExW(0, cls.c_str(), WIDEN(PRODUCT_NAME), style, CW_USEDEFAULT, 0, 100, 100, nullptr, nullptr, inst, nullptr);
    if (!w) return 1;
    ChangeWindowMessageFilterEx(w, g_msgTaskbar, MSGFLT_ALLOW, nullptr);
    RECT r{0, 0, Px(364), Px(kHasSource ? 412 : 392)};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, g_dpi);
    SetWindowPos(w, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    Poll(true);
    if (!quiet) ShowNearTray();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        if (!(PrinterSettingsWindow() && IsDialogMessageW(PrinterSettingsWindow(), &msg)) && !(DevicesWindow() && IsDialogMessageW(DevicesWindow(), &msg)) && !IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    Gdiplus::GdiplusShutdown(gt);
    return 0;
}
