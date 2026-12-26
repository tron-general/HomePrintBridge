// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/****************************************************************************************
 파일: tray/devices.cpp
 기능: 기기 목록 창. 인쇄를 요청한 기기를 허용하거나 거부하고, 이름을 바꾸거나 지운다.
       목록은 서비스가 가지고 있으며, 이 창은 파이프로 조회하고 바꾸기를 요청하기만 한다.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
****************************************************************************************/
#include "devices.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <ctime>
#include <map>

#include "../src/control.h"
#include "pipe.h"

namespace {
enum { IdRows = 300, IdInfo, IdAllow, IdDeny, IdRename, IdForget, IdAsk };
constexpr UINT WM_RELOAD = WM_APP + 10;
HWND g_w, g_owner;
HINSTANCE g_inst;
HFONT g_font;
int g_dpi = 96;
DWORD g_pid;
bool g_fill = false;                // 목록을 다시 채우는 중. 선택이 바뀐 것으로 처리하지 않는다
bool g_ask = true;
std::vector<DeviceRow> g_rows;      // 화면의 줄과 같은 순서
std::string g_raw;                  // 화면에 보인 서비스의 답. 달라졌을 때만 다시 그린다
std::string g_mac;                  // 고른 기기. 줄 번호는 목록이 바뀌면 다른 기기를 가리킬 수 있어 MAC으로 기억한다

/************************
 창 안의 컨트롤을 구한다.
 @param id 컨트롤 번호
 @return 창 핸들
************************/
HWND Item(int id) { return GetDlgItem(g_w, id); }
/*********************************************
 고른 기기를 구한다.
 @return 목록의 기기. 고른 것이 없으면 nullptr
*********************************************/
const DeviceRow* Selected() {
    for (auto& r : g_rows) if (!g_mac.empty() && r.mac == g_mac) return &r;
    return nullptr;
}
/*********************************************************************
 화면에 보일 기기 이름을 구한다.
 @param r 기기
 @return 정한 이름. 없으면 기기가 알린 이름, 그것도 없으면 "이름 없음"
*********************************************************************/
std::wstring NameOf(const DeviceRow& r) { return !r.name.empty() ? r.name : !r.claimed.empty() ? r.claimed : L"이름 없음"; }
/************************
 상태를 글자로 바꾼다.
 @param r 기기
 @return 화면에 보일 상태
************************/
std::wstring StateOf(const DeviceRow& r) { return r.wait ? r.known ? L"대기 중 (이전에 거부)" : L"대기 중" : r.allow ? L"허용" : L"거부"; }
/*******************************************************
 고른 기기에 따라 설명을 바꾸고, 할 수 없는 단추를 끈다.
 @return 없음
*******************************************************/
void UpdateButtons() {
    const DeviceRow* r = Selected(); std::wstring s;
    if (r && r->wait) {
        if (!r->claimed.empty()) s = L"기기가 알린 이름: " + r->claimed + L" (사실이 아닐 수 있습니다)\n";
        s += L"인쇄 허용을 기다리는 작업 " + std::to_wstring(r->jobs) + L"개 · " + r->printer;
    } else if (r) s = r->allow ? L"이 기기는 묻지 않고 인쇄합니다." : L"이 기기가 다시 인쇄를 요청하면 또 묻습니다.";
    SetWindowTextW(Item(IdInfo), s.c_str());
    const HWND focus = GetFocus();
    EnableWindow(Item(IdAllow), r && (r->wait || !r->allow)); EnableWindow(Item(IdDeny), r && (r->wait || r->allow));
    EnableWindow(Item(IdRename), r && !r->wait); EnableWindow(Item(IdForget), r && !r->wait);
    if (focus && !IsWindowEnabled(focus)) SetFocus(Item(IdRows));       // 누른 단추가 꺼지면 키보드로 계속 쓸 수 있게 목록으로
}
/********************************************************************************
 서비스에서 목록을 다시 읽어 화면에 채운다. 고른 기기는 MAC으로 찾아 다시 고른다.
 @param force true면 달라지지 않았어도 다시 채우고, 실패하면 이유를 알린다
 @return 없음
********************************************************************************/
void Reload(bool force) {
    if (ListView_GetEditControl(Item(IdRows))) return;      // 이름을 고치는 중에는 줄을 바꾸지 않는다
    std::vector<DeviceRow> rows; std::string raw; std::wstring error;
    if (!FetchDevices(g_pid, rows, g_ask, raw, error)) {
        SetWindowTextW(Item(IdInfo), error.c_str());
        if (force) MessageBoxW(g_w, error.c_str(), WIDEN(PRODUCT_NAME), MB_ICONWARNING);
        g_raw.clear();
        return;
    }
    if (!force && raw == g_raw) return;
    HWND l = Item(IdRows); const int top = ListView_GetTopIndex(l);
    g_fill = true; g_rows = std::move(rows); g_raw = raw;
    SendMessageW(l, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(l);
    for (size_t i = 0; i < g_rows.size(); ++i) {
        const DeviceRow& r = g_rows[i]; wchar_t when[32] = L"방금"; tm t{};
        if (!r.wait && !localtime_s(&t, &r.time)) wcsftime(when, 32, L"%Y-%m-%d %H:%M", &t);
        const std::wstring cells[] = {NameOf(r), StateOf(r), Wide(r.mac), r.ip, when};
        LVITEMW it{LVIF_TEXT}; it.iItem = (int)i; it.pszText = (LPWSTR)cells[0].c_str(); ListView_InsertItem(l, &it);
        for (int c = 1; c < 5; ++c) ListView_SetItemText(l, (int)i, c, (LPWSTR)cells[c].c_str());
        if (r.mac == g_mac) ListView_SetItemState(l, (int)i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    if (top > 0 && top < (int)g_rows.size()) { ListView_EnsureVisible(l, (int)g_rows.size() - 1, FALSE); ListView_EnsureVisible(l, top, FALSE); }
    SendMessageW(l, WM_SETREDRAW, TRUE, 0); InvalidateRect(l, nullptr, TRUE);
    g_fill = false;
    if (!Selected()) g_mac.clear();
    SendMessageW(Item(IdAsk), BM_SETCHECK, g_ask ? BST_CHECKED : BST_UNCHECKED, 0);
    UpdateButtons();
}
/********************************************************************
 서비스에 변경을 요청하고 목록을 다시 읽는다. 거절되면 이유를 알린다.
 @param rq 요청
 @return 없음
********************************************************************/
void Send(const std::string& rq) {
    std::wstring error; const std::string r = AskService(g_pid, rq, error);
    if (r != "OK") {
        if (r == "ERR not waiting" || r == "ERR changed meanwhile") error = L"그 사이 기기의 상태가 바뀌어 적용하지 않았습니다. 목록을 다시 확인해 주세요.";
        else if (r == "ERR too many devices") error = L"허용한 기기가 200대라 더 넣을 수 없습니다. 쓰지 않는 기기를 지워 주세요.";
        else if (r == "ERR cannot save") error = L"목록을 저장하지 못해 바꾸지 않았습니다.";
        else if (error.empty()) error = L"요청이 거절되었습니다. (" + Wide(r) + L")";
        MessageBoxW(g_w, error.c_str(), WIDEN(PRODUCT_NAME), MB_ICONWARNING);
    }
    if (g_w) Reload(r == "OK");
}
/***********************************************************************
 고른 기기를 허용하거나 거부한다. 화면에 보인 번호나 상태를 함께 보낸다.
 @param allow true면 허용, false면 거부
 @return 없음
***********************************************************************/
void Decide(bool allow) {
    const DeviceRow* r = Selected(); if (!r) return;
    if (r->wait) Send(std::string(allow ? "ALLOW" : "DENY") + "\nask=" + std::to_string(r->wait) + "\nmac=" + r->mac + (allow ? "\nname=" : ""));
    else if (r->allow != allow) Send("CHANGE\nmac=" + r->mac + "\nstate=" + (r->allow ? "allow" : "deny") + "\nto=" + (allow ? "allow" : "deny"));
}
/****************************************
 확인을 받고 고른 기기를 목록에서 지운다.
 @return 없음
****************************************/
void Forget() {
    const DeviceRow* p = Selected(); if (!p || p->wait) return;
    const DeviceRow r = *p;         // 확인하는 동안 목록이 바뀔 수 있어 복사한다
    if (MessageBoxW(g_w, (L"'" + NameOf(r) + L"' 기기를 목록에서 지울까요?\n다음에 인쇄하면 다시 묻습니다.").c_str(), WIDEN(PRODUCT_NAME), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES)
        Send("FORGET\nmac=" + r.mac + "\nstate=" + (r.allow ? "allow" : "deny"));
}
/***********************************************
 고른 기기의 이름을 목록 안에서 고치기 시작한다.
 @return 없음
***********************************************/
void Rename() {
    const DeviceRow* r = Selected(); if (!r || r->wait) return;
    SetFocus(Item(IdRows)); ListView_EditLabel(Item(IdRows), (int)(r - g_rows.data()));
}
/**********************************************************
 "허용한 기기만 인쇄" 설정을 바꾼다. 끌 때는 확인을 받는다.
 @return 없음
**********************************************************/
void ToggleAsk() {
    const bool on = !g_ask;
    if (!on && MessageBoxW(g_w, L"확인을 끄면 같은 네트워크의 모든 기기가 묻지 않고 인쇄할 수 있습니다.\n기다리는 작업도 바로 인쇄합니다. 끌까요?", WIDEN(PRODUCT_NAME), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    Send(on ? "ASK\non=1" : "ASK\non=0");
}

/***********************************************************************
 창의 컨트롤을 만들고 배치한다. g_dpi와 글꼴이 준비된 뒤 한 번 호출한다.
 @return 없음
***********************************************************************/
void Build() {
    auto px = [](int v) { return MulDiv(v, g_dpi, 96); };
    auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), g_w, (HMENU)(INT_PTR)id, g_inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        return c;
    };
    add(L"STATIC", L"인쇄를 요청한 기기", 0, -1, 16, 14, 400, 20);
    HWND l = add(WC_LISTVIEWW, L"인쇄를 요청한 기기", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_EDITLABELS | LVS_NOSORTHEADER | WS_TABSTOP, IdRows, 16, 38, 688, 236, WS_EX_CLIENTEDGE);
    ListView_SetExtendedListViewStyle(l, LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP | LVS_EX_DOUBLEBUFFER);
    const std::pair<const wchar_t*, int> cols[] = {{L"이름", 160}, {L"상태", 146}, {L"MAC 주소", 132}, {L"마지막 IP", 102}, {L"마지막 요청", 124}};
    for (int i = 0; i < 5; ++i) { LVCOLUMNW c{LVCF_TEXT | LVCF_WIDTH}; c.pszText = (LPWSTR)cols[i].first; c.cx = px(cols[i].second); ListView_InsertColumn(l, i, &c); }
    add(L"STATIC", L"", SS_NOPREFIX, IdInfo, 16, 282, 688, 40);
    add(L"BUTTON", L"허용", WS_TABSTOP, IdAllow, 16, 330, 100, 32); add(L"BUTTON", L"거부", WS_TABSTOP, IdDeny, 124, 330, 100, 32);
    add(L"BUTTON", L"이름 바꾸기", WS_TABSTOP, IdRename, 248, 330, 110, 32); add(L"BUTTON", L"삭제", WS_TABSTOP, IdForget, 366, 330, 90, 32);
    add(L"BUTTON", L"닫기", BS_DEFPUSHBUTTON | WS_TABSTOP, IDCANCEL, 604, 330, 100, 32);      // Enter로 실수로 허용하지 않게 기본 단추는 닫기
    add(L"BUTTON", L"허용한 기기만 인쇄 (다른 기기가 인쇄하면 알림으로 묻기)", BS_CHECKBOX | WS_TABSTOP, IdAsk, 16, 376, 688, 22);
}

/*****************************************************
 기기 목록 창의 메시지를 처리한다. Windows가 호출한다.
 @param w 창 핸들
 @param m 메시지 번호
 @param wp 메시지별 첫 번째 값
 @param lp 메시지별 두 번째 값
 @return 메시지별 처리 결과
*****************************************************/
LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND:
        if (HIWORD(wp)) return 0;       // 이름 편집 칸의 번호가 IDOK와 같아서, 글자를 칠 때마다 오는 알림을 확인 단추로 받지 않게 한다
        switch (LOWORD(wp)) {
        case IDOK: case IDCANCEL:
            if (HWND e = ListView_GetEditControl(Item(IdRows))) SendMessageW(e, WM_KEYDOWN, LOWORD(wp) == IDOK ? VK_RETURN : VK_ESCAPE, 0);
            else DestroyWindow(w);
            break;
        case IdAllow: Decide(true); break;
        case IdDeny: Decide(false); break;
        case IdRename: Rename(); break;
        case IdForget: Forget(); break;
        case IdAsk: ToggleAsk(); break;
        }
        return 0;
    case WM_NOTIFY: {
        auto* n = (NMHDR*)lp;
        if (n->idFrom != IdRows) return 0;
        if (n->code == LVN_ITEMCHANGED && !g_fill) {
            const int i = ListView_GetNextItem(n->hwndFrom, -1, LVNI_SELECTED);
            g_mac = i >= 0 && i < (int)g_rows.size() ? g_rows[(size_t)i].mac : std::string(); UpdateButtons();
        } else if (n->code == LVN_KEYDOWN) {
            if (((NMLVKEYDOWN*)lp)->wVKey == VK_F2) Rename();
            if (((NMLVKEYDOWN*)lp)->wVKey == VK_DELETE) Forget();
        } else if (n->code == LVN_BEGINLABELEDITW) { const DeviceRow* r = Selected(); return !r || r->wait; }
        else if (n->code == LVN_ENDLABELEDITW) {
            const DeviceRow* r = Selected(); auto* d = (NMLVDISPINFOW*)lp;
            // 편집이 끝난 뒤 보낸다. 받은 쪽에서 문자열을 지운다
            if (r && d->item.pszText) PostMessageW(w, WM_RELOAD, 0, (LPARAM)new std::string("RENAME\nmac=" + r->mac + "\nstate=" + (r->allow ? "allow" : "deny") + "\nname=" + Utf8(d->item.pszText)));
            return FALSE;
        } else if (n->code == LVN_GETEMPTYMARKUP) {
            auto* e = (NMLVEMPTYMARKUP*)lp; e->dwFlags = EMF_CENTERED; wcscpy_s(e->szMarkup, L"아직 인쇄를 요청한 기기가 없습니다."); return TRUE;
        }
        return 0;
    }
    case WM_RELOAD: { auto* rq = (std::string*)lp; Send(*rq); delete rq; return 0; }
    case WM_CTLCOLORSTATIC: SetBkMode((HDC)wp, OPAQUE); SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW)); return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_CLOSE: DestroyWindow(w); return 0;
    case WM_DESTROY: g_w = nullptr; DeleteObject(g_font); g_rows.clear(); g_raw.clear(); g_mac.clear(); if (g_owner && IsWindowVisible(g_owner)) SetForegroundWindow(g_owner); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
}  // namespace

/*****************************************************************
 서비스에서 기기 목록을 읽는다. 기다리는 기기가 맨 위에 온다.
 @param servicePid 서비스의 프로세스 ID
 @param rows 기기 목록을 받는다. 같은 기기는 한 번만 나온다
 @param ask "허용한 기기만 인쇄"가 켜져 있는지를 받는다
 @param raw 서비스의 답 원문을 받는다. 달라졌는지 비교하는 데 쓴다
 @param error 실패했을 때 화면에 보일 이유를 받는다
 @return 읽었으면 true
*****************************************************************/
bool FetchDevices(DWORD servicePid, std::vector<DeviceRow>& rows, bool& ask, std::string& raw, std::wstring& error) {
    raw = AskService(servicePid, "DEVICES", error); rows.clear();
    if (raw.rfind("OK\n", 0)) { if (error.empty()) error = L"실행 중인 서비스가 기기 목록을 지원하지 않습니다. 최신 설치 파일로 다시 설치해 주세요."; return false; }
    for (size_t a = 3, e; (e = raw.find('\n', a)) != raw.npos; a = e + 1) {
        const std::string l = raw.substr(a, e - a); const size_t q = l.find('='); if (q == l.npos) continue;
        const std::string k = l.substr(0, q), v = l.substr(q + 1);
        if (k == "ask") { ask = v == "1"; continue; }
        if (k == "wait" || k == "device") { rows.emplace_back(); if (k == "wait") rows.back().wait = atoi(v.c_str()); else rows.back().known = true; continue; }
        if (rows.empty()) continue;
        DeviceRow& r = rows.back();
        if (k == "mac") r.mac = v; else if (k == "name") r.name = Wide(v); else if (k == "claimed") r.claimed = Wide(v); else if (k == "ip") r.ip = Wide(v);
        else if (k == "printer") r.printer = Wide(v); else if (k == "jobs") r.jobs = atoi(v.c_str()); else if (k == "time") r.time = atoll(v.c_str());
        else if (k == "denied") r.known = v == "1"; else if (k == "state") r.allow = v == "allow";
    }
    std::erase_if(rows, [&](auto& r) { return !r.wait && std::any_of(rows.begin(), rows.end(), [&](auto& x) { return x.wait && x.mac == r.mac; }); });
    std::stable_sort(rows.begin(), rows.end(), [](auto& x, auto& y) { return x.wait && y.wait ? x.wait < y.wait : (x.wait != 0) != (y.wait != 0) ? x.wait != 0 : x.time > y.time; });
    return true;
}
/*****************************************
 열려 있는 기기 목록 창을 구한다.
 @return 창 핸들. 열려 있지 않으면 nullptr
*****************************************/
HWND DevicesWindow() { return g_w; }
/***************************************************************************
 기기 목록 창이 열려 있으면 바뀐 내용을 반영한다. 트레이가 2초마다 호출한다.
 @param servicePid 서비스의 프로세스 ID. 서비스가 다시 시작되면 달라진다
 @return 없음
***************************************************************************/
void RefreshDevices(DWORD servicePid) { if (g_w) { g_pid = servicePid; Reload(false); } }
/**************************************************************************************************
 기기 목록 창을 연다. 이미 열려 있으면 앞으로 가져온다. 기다리는 기기가 있으면 첫 번째를 골라 둔다.
 @param inst 이 프로그램의 인스턴스 핸들
 @param owner 트레이 창
 @param servicePid 서비스의 프로세스 ID
 @return 없음
**************************************************************************************************/
void OpenDevices(HINSTANCE inst, HWND owner, DWORD servicePid) {
    g_pid = servicePid;
    if (g_w) { SetForegroundWindow(g_w); Reload(false); return; }
    g_inst = inst; g_owner = owner;
    std::vector<DeviceRow> rows; std::string raw; std::wstring error;
    if (!FetchDevices(servicePid, rows, g_ask, raw, error)) { MessageBoxW(IsWindowVisible(owner) ? owner : nullptr, error.c_str(), WIDEN(PRODUCT_NAME), MB_ICONWARNING); return; }
    if (!rows.empty() && rows[0].wait) g_mac = rows[0].mac;
    static bool once = false; const wchar_t* const cls = WIDEN(PRODUCT_ID) L"Devices";
    if (!once) {
        WNDCLASSEXW wc{sizeof wc}; wc.lpfnWndProc = Proc; wc.hInstance = inst; wc.lpszClassName = cls;
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc); once = true;
    }
    g_dpi = (int)GetDpiForWindow(owner);
    g_font = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Malgun Gothic");
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT rc{0, 0, MulDiv(720, g_dpi, 96), MulDiv(412, g_dpi, 96)}; AdjustWindowRectExForDpi(&rc, style, FALSE, WS_EX_CONTROLPARENT, g_dpi);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTOPRIMARY), &mi); const RECT a = mi.rcWork;
    // 트레이 창이 숨어 있어도 보이도록 소유자 없이 만든다
    g_w = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_APPWINDOW, cls, L"기기 목록", style, std::max(a.left, (a.left + a.right - w) / 2), std::max(a.top, (a.top + a.bottom - h) / 2), w, h, nullptr, nullptr, inst, nullptr);
    if (!g_w) { DeleteObject(g_font); return; }
    Build(); Reload(true);
    if (!g_w) return;
    ShowWindow(g_w, SW_SHOW); SetForegroundWindow(g_w); SetFocus(Item(IdRows));
}
