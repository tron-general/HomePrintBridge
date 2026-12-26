// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*************************************************************************
 파일: tray/settings.cpp
 기능: 프린터 설정 창. 일반/포토, 용지, 품질 등 휴대폰에 알릴 값을 정한다.
       값은 명명된 파이프로 서비스에 보내며, 저장과 검사는 서비스가 한다.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
*************************************************************************/
#include "settings.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>
#include <map>
#include <vector>

#include "../src/control.h"
#include "pipe.h"

namespace {
enum { IdDocument = 200, IdPhoto, IdBoth, IdSizes, IdTypes, IdSize, IdType, IdDraft, IdNormal, IdHigh, IdQuality, IdHires, IdColor, IdDuplex, IdReset, IdSave };
using Fields = std::map<std::string, std::string>;
using Names = std::vector<std::string>;

/**********************
 창에 표시할 용지 이름.
**********************/
struct Label { const char* name; const wchar_t* text; };
const Label kSizes[] = {
    {"iso_a4_210x297mm", L"A4"}, {"iso_a3_297x420mm", L"A3"}, {"iso_a5_148x210mm", L"A5"}, {"iso_a6_105x148mm", L"A6"},
    {"jis_b4_257x364mm", L"B4"}, {"jis_b5_182x257mm", L"B5"}, {"iso_b5_176x250mm", L"B5 (ISO)"}, {"na_letter_8.5x11in", L"Letter"},
    {"na_legal_8.5x14in", L"Legal"}, {"na_ledger_11x17in", L"Ledger"}, {"na_executive_7.25x10.5in", L"Executive"},
    {"na_index-4x6_4x6in", L"사진 4x6"}, {"na_5x7_5x7in", L"사진 5x7"}, {"oe_photo-l_3.5x5in", L"사진 3.5x5"}, {"na_govt-letter_8x10in", L"사진 8x10"},
    {"jpn_hagaki_100x148mm", L"엽서"}, {"na_number-10_4.125x9.5in", L"봉투 #10"}, {"iso_dl_110x220mm", L"봉투 DL"},
    {"iso_c5_162x229mm", L"봉투 C5"}, {"iso_c6_114x162mm", L"봉투 C6"}, {"na_monarch_3.875x7.5in", L"봉투 Monarch"}};
const Label kTypes[] = {
    {"stationery", L"일반 용지"}, {"stationery-inkjet", L"잉크젯 용지"}, {"photographic", L"사진 용지"}, {"photographic-glossy", L"광택 사진지"},
    {"photographic-high-gloss", L"고광택 사진지"}, {"photographic-semi-gloss", L"반광택 사진지"}, {"photographic-satin", L"새틴 사진지"},
    {"photographic-matte", L"무광택 사진지"}, {"cardstock", L"카드 용지"}, {"envelope", L"봉투"}, {"labels", L"라벨 용지"},
    {"transparency", L"투명 용지(OHP)"}, {"stationery-heavyweight", L"두꺼운 용지"}, {"stationery-lightweight", L"얇은 용지"},
    {"stationery-recycled", L"재생 용지"}, {"stationery-bond", L"본드 용지"}, {"stationery-cotton", L"코튼 용지"},
    {"stationery-prepunched", L"천공 용지"}, {"stationery-preprinted", L"인쇄된 용지"}, {"stationery-letterhead", L"레터헤드"}};

HWND g_w, g_owner;
HINSTANCE g_inst;
HFONT g_font, g_bold;
int g_dpi = 96;
bool g_fill = false;                // 코드가 값을 채우는 중. 사용자가 바꾼 것으로 처리하지 않는다
DWORD g_pid;
Fields g_f;                         // 서비스가 보낸 기능과 설정
Names g_sizes, g_types;             // 목록에 보이는 순서

/******************************
 공백으로 구분한 낱말을 나눈다.
 @param s 원본 문자열
 @return 낱말 목록
******************************/
Names Split(const std::string& s) {
    Names r;
    for (size_t a = 0; a < s.size();) { size_t e = std::min(s.find(' ', a), s.size()); if (e > a) r.push_back(s.substr(a, e - a)); a = e + 1; }
    return r;
}
/****************************
 목록에 값이 있는지 확인한다.
 @param v 목록
 @param x 찾을 값
 @return 있으면 true
****************************/
bool Has(const Names& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }


/***********************************************
 용지 크기나 종류를 화면에 보일 이름으로 바꾼다.
 @param name IPP 이름
 @param size true면 용지 크기, false면 용지 종류
 @return 화면에 보일 이름
***********************************************/
std::wstring Text(const std::string& name, bool size) {
    if (!size) { for (auto& t : kTypes) if (name == t.name) return t.text; return Wide(name); }
    std::string d = name.substr(name.rfind('_') + 1);
    const bool in = d.size() > 2 && !d.compare(d.size() - 2, 2, "in");
    if (d.size() > 2) d.resize(d.size() - 2);
    if (const size_t x = d.find('x'); x != d.npos) d = d.substr(0, x) + " x " + d.substr(x + 1);
    const std::wstring dim = Wide(d) + (in ? L" 인치" : L" mm");
    for (auto& s : kSizes) if (name == s.name) return std::wstring(s.text) + L"  (" + dim + L")";
    return dim;
}

/************************
 창 안의 컨트롤을 구한다.
 @param id 컨트롤 번호
 @return 창 핸들
************************/
HWND Item(int id) { return GetDlgItem(g_w, id); }
/***********************************************
 체크 상자나 라디오 단추가 켜져 있는지 확인한다.
 @param id 컨트롤 번호
 @return 켜져 있으면 true
***********************************************/
bool Checked(int id) { return SendMessageW(Item(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
/**************************************
 체크 상자나 라디오 단추를 켜거나 끈다.
 @param id 컨트롤 번호
 @param on 켤지
 @return 없음
**************************************/
void Check(int id, bool on) { SendMessageW(Item(id), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0); }
/******************************
 목록에서 체크한 항목을 구한다.
 @param id IdSizes 또는 IdTypes
 @return IPP 이름 목록
******************************/
Names Picked(int id) {
    const Names& all = id == IdSizes ? g_sizes : g_types; Names r;
    for (size_t i = 0; i < all.size(); ++i) if (ListView_GetCheckState(Item(id), (int)i)) r.push_back(all[i]);
    return r;
}
/*************************************************************************
 콤보 상자에서 고른 값을 구한다. 항목에는 목록에서의 순서가 저장되어 있다.
 @param id IdSize 또는 IdType
 @return IPP 이름. 고른 것이 없으면 빈 문자열
*************************************************************************/
std::string Chosen(int id) {
    const LRESULT i = SendMessageW(Item(id), CB_GETCURSEL, 0, 0);
    if (i == CB_ERR) return {};
    return (id == IdSize ? g_sizes : g_types)[(size_t)SendMessageW(Item(id), CB_GETITEMDATA, i, 0)];
}
/****************************************************************
 기본 크기나 기본 종류의 콤보 상자를 체크한 항목으로 다시 채운다.
 @param list IdSizes 또는 IdTypes
 @param want 고를 값. 목록에 없으면 첫 항목을 고른다
 @return 없음
****************************************************************/
void FillCombo(int list, const std::string& want) {
    const bool size = list == IdSizes; const Names& all = size ? g_sizes : g_types; const Names on = Picked(list);
    HWND c = Item(size ? IdSize : IdType); SendMessageW(c, CB_RESETCONTENT, 0, 0);
    int sel = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        if (!Has(on, all[i])) continue;
        const LRESULT k = SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)Text(all[i], size).c_str());
        SendMessageW(c, CB_SETITEMDATA, k, (LPARAM)i);
        if (all[i] == want) sel = (int)k;
    }
    SendMessageW(c, CB_SETCURSEL, sel, 0);
}
/*************************************************************************
 기본 품질의 콤보 상자를 체크한 품질로 다시 채운다.
 @param want 고를 품질 (3 초안, 4 보통, 5 고품질). 없으면 첫 항목을 고른다
 @return 없음
*************************************************************************/
void FillQuality(int want) {
    HWND c = Item(IdQuality); SendMessageW(c, CB_RESETCONTENT, 0, 0); int sel = 0;
    const wchar_t* const names[] = {L"초안", L"보통", L"고품질"};
    for (int q = 3; q <= 5; ++q) {
        if (!Checked(IdDraft + q - 3)) continue;
        const LRESULT k = SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)names[q - 3]); SendMessageW(c, CB_SETITEMDATA, k, q);
        if (q == want) sel = (int)k;
    }
    SendMessageW(c, CB_SETCURSEL, sel, 0);
}
/**********************************************************************************************
 저장할 수 있는 상태인지에 따라 단추를 켜고 끈다. 용지 크기, 종류, 품질을 하나씩은 골라야 한다.
 @return 없음
**********************************************************************************************/
void UpdateButtons() {
    EnableWindow(Item(IdSave), !Picked(IdSizes).empty() && !Picked(IdTypes).empty() && (Checked(IdDraft) || Checked(IdNormal) || Checked(IdHigh)));
    EnableWindow(Item(IdHires), Checked(IdHigh));
}
/********************************
 목록에서 정해진 항목만 체크한다.
 @param id IdSizes 또는 IdTypes
 @param on 체크할 IPP 이름
 @return 없음
********************************/
void Pick(int id, const Names& on) {
    const Names& all = id == IdSizes ? g_sizes : g_types; bool first = true;
    for (size_t i = 0; i < all.size(); ++i) {
        const bool c = Has(on, all[i]); ListView_SetCheckState(Item(id), (int)i, c);
        if (c && first) { first = false; ListView_EnsureVisible(Item(id), (int)i, FALSE); }
    }
}
/*************************************
 서비스가 보낸 설정으로 화면을 채운다.
 @param f 항목별 값
 @return 없음
*************************************/
void Show(Fields& f) {
    g_fill = true;
    CheckRadioButton(g_w, IdDocument, IdBoth, f["kind"] == "document" ? IdDocument : f["kind"] == "photo" ? IdPhoto : IdBoth);
    Pick(IdSizes, Split(f["sizes"])); Pick(IdTypes, Split(f["types"]));
    FillCombo(IdSizes, f["size"]); FillCombo(IdTypes, f["type"]);
    const Names q = Split(f["qualities"]);
    for (int i = 0; i < 3; ++i) Check(IdDraft + i, Has(q, std::to_string(i + 3)));
    FillQuality(atoi(f["quality"].c_str()));
    Check(IdHires, f["hires"] == "1");
    Check(IdColor, f["cancolor"] == "1" && f["color"] == "1"); EnableWindow(Item(IdColor), f["cancolor"] == "1");
    Check(IdDuplex, f["canduplex"] == "1" && f["duplex"] == "1"); EnableWindow(Item(IdDuplex), f["canduplex"] == "1");
    UpdateButtons();
    g_fill = false;
}
/********************************************************************************************
 일반이나 포토를 골랐을 때 알맞은 용지와 품질을 미리 골라 준다. 사용자가 이어서 바꿀 수 있다.
 @param photo true면 포토 프린터, false면 일반 프린터
 @return 없음
********************************************************************************************/
void Preset(bool photo) {
    Names sizes, types;
    for (auto& s : g_sizes) if (photo ? s == "na_index-4x6_4x6in" || s == "na_5x7_5x7in" || s == "oe_photo-l_3.5x5in" || s == "iso_a4_210x297mm"
                                      : s == "iso_a4_210x297mm" || s == "na_letter_8.5x11in") sizes.push_back(s);
    for (auto& t : g_types) if (!t.compare(0, 12, "photographic") == photo && (photo || t == "stationery")) types.push_back(t);
    g_fill = true;
    Pick(IdSizes, sizes.empty() ? Split(g_f["sizes"]) : sizes); Pick(IdTypes, types.empty() ? Names{g_types[0]} : types);
    FillCombo(IdSizes, photo ? "na_index-4x6_4x6in" : "iso_a4_210x297mm"); FillCombo(IdTypes, photo ? "photographic-glossy" : "stationery");
    for (int i = 0; i < 3; ++i) Check(IdDraft + i, i > 0 || !photo);
    FillQuality(photo ? 5 : 4); Check(IdHires, photo);
    UpdateButtons();
    g_fill = false;
}
/*******************************************************************************
 화면의 값을 서비스로 보내 저장한다. 성공하면 창을 닫고, 실패하면 이유를 알린다.
 @param reset true면 저장된 설정을 지워 기본값으로 되돌린다
 @return 없음
*******************************************************************************/
void Save(bool reset) {
    std::string rq = (reset ? "RESET\nid=" : "SET\nid=") + g_f["id"] + "\n";
    if (!reset) {
        auto join = [](const Names& v) { std::string s; for (auto& x : v) s += (s.empty() ? "" : " ") + x; return s; };
        // 바꿀 수 없는 항목(지원하지 않는 컬러, 양면)은 받은 값을 그대로 돌려준다
        auto flag = [&](int id, const char* can, const char* key) { return can && g_f[can] != "1" ? g_f[key] : std::string(Checked(id) ? "1" : "0"); };
        std::string q; for (int i = 0; i < 3; ++i) if (Checked(IdDraft + i)) q += (q.empty() ? "" : " ") + std::to_string(i + 3);
        const LRESULT k = SendMessageW(Item(IdQuality), CB_GETCURSEL, 0, 0);
        rq += "kind=" + std::string(Checked(IdDocument) ? "document" : Checked(IdPhoto) ? "photo" : "both") + "\nsizes=" + join(Picked(IdSizes)) +
              "\nsize=" + Chosen(IdSize) + "\ntypes=" + join(Picked(IdTypes)) + "\ntype=" + Chosen(IdType) + "\nqualities=" + q +
              "\nquality=" + std::to_string(SendMessageW(Item(IdQuality), CB_GETITEMDATA, k, 0)) + "\nhires=" + (Checked(IdHigh) ? flag(IdHires, nullptr, "") : "0") +
              "\ncolor=" + flag(IdColor, "cancolor", "color") + "\nduplex=" + flag(IdDuplex, "canduplex", "duplex") + "\n";
    }
    std::wstring error; HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    const std::string r = AskService(g_pid, rq, error);
    SetCursor(old);
    if (r == "OK") { DestroyWindow(g_w); return; }
    if (error.empty()) error = L"저장하지 못했습니다. (" + Wide(r) + L")";
    MessageBoxW(g_w, error.c_str(), WIDEN(PRODUCT_NAME), MB_ICONWARNING);
}

/****************************************************************************
 설정 창의 컨트롤을 만들고 배치한다. g_dpi와 글꼴이 준비된 뒤 한 번 호출한다.
 @return 없음
****************************************************************************/
void Build() {
    auto px = [](int v) { return MulDiv(v, g_dpi, 96); };
    auto add = [&](const wchar_t* cls, const std::wstring& text, DWORD style, int id, int x, int y, int w, int h, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, text.c_str(), WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), g_w, (HMENU)(INT_PTR)id, g_inst, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        return c;
    };
    const DWORD tab = WS_TABSTOP, check = BS_AUTOCHECKBOX | WS_TABSTOP, combo = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP;
    HWND title = add(L"STATIC", Wide(g_f["display"]), SS_NOPREFIX | SS_ENDELLIPSIS, -1, 16, 14, 448, 22);
    SendMessageW(title, WM_SETFONT, (WPARAM)g_bold, TRUE);
    add(L"STATIC", L"프린터 종류", 0, -1, 16, 48, 90, 20);
    add(L"BUTTON", L"일반 프린터", BS_AUTORADIOBUTTON | WS_GROUP | tab, IdDocument, 110, 46, 106, 22);
    add(L"BUTTON", L"포토 프린터", BS_AUTORADIOBUTTON, IdPhoto, 220, 46, 106, 22);
    add(L"BUTTON", L"겸용", BS_AUTORADIOBUTTON, IdBoth, 330, 46, 100, 22);
    add(L"STATIC", L"들어 있는 용지 크기", WS_GROUP, -1, 16, 80, 210, 20); add(L"STATIC", L"용지 종류", 0, -1, 248, 80, 210, 20);
    for (bool size : {true, false}) {
        HWND l = add(WC_LISTVIEWW, size ? L"들어 있는 용지 크기" : L"용지 종류", LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL | LVS_SHOWSELALWAYS | tab,
                     size ? IdSizes : IdTypes, size ? 16 : 248, 102, 216, 168, WS_EX_CLIENTEDGE);
        ListView_SetExtendedListViewStyle(l, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
        LVCOLUMNW col{LVCF_WIDTH}; col.cx = px(216 - 8) - GetSystemMetricsForDpi(SM_CXVSCROLL, g_dpi); ListView_InsertColumn(l, 0, &col);
        const Names& all = size ? g_sizes : g_types;
        for (size_t i = 0; i < all.size(); ++i) {
            const std::wstring s = Text(all[i], size); LVITEMW it{LVIF_TEXT}; it.iItem = (int)i; it.pszText = (LPWSTR)s.c_str(); ListView_InsertItem(l, &it);
        }
    }
    add(L"STATIC", L"기본 크기", 0, -1, 16, 280, 210, 18); add(L"STATIC", L"기본 종류", 0, -1, 248, 280, 210, 18);
    add(L"COMBOBOX", L"", combo, IdSize, 16, 300, 216, 300); add(L"COMBOBOX", L"", combo, IdType, 248, 300, 216, 300);
    add(L"STATIC", L"인쇄 품질", 0, -1, 16, 344, 76, 20);
    add(L"BUTTON", L"초안", check, IdDraft, 96, 342, 60, 22); add(L"BUTTON", L"보통", check, IdNormal, 160, 342, 60, 22); add(L"BUTTON", L"고품질", check, IdHigh, 224, 342, 74, 22);
    add(L"STATIC", L"기본", SS_RIGHT, -1, 300, 344, 40, 20); add(L"COMBOBOX", L"", combo, IdQuality, 348, 340, 116, 200);
    add(L"BUTTON", L"고품질은 600dpi로 인쇄 (더 선명하지만 느림)", check, IdHires, 96, 370, 368, 22);
    add(L"STATIC", L"기능", 0, -1, 16, 402, 76, 20);
    add(L"BUTTON", L"컬러", check, IdColor, 96, 400, 60, 22); add(L"BUTTON", L"양면", check, IdDuplex, 160, 400, 60, 22);
    add(L"STATIC", g_f["drivertypes"].empty() ? L"이 프린터의 드라이버는 용지 종류를 알려 주지 않습니다. 휴대폰에는 고른 종류가 보이지만, 실제 인쇄에는 Windows 인쇄 기본 설정의 용지 종류가 쓰입니다."
                                              : L"휴대폰에서 고른 용지 종류와 품질이 드라이버에 적용됩니다. 휴대폰에 새 설정이 보이기까지 시간이 걸릴 수 있습니다.",
        SS_NOPREFIX, -1, 16, 432, 448, 40);
    add(L"BUTTON", L"기본값으로", tab | WS_GROUP, IdReset, 16, 482, 110, 32); add(L"BUTTON", L"저장", BS_DEFPUSHBUTTON | tab, IdSave, 256, 482, 100, 32);
    add(L"BUTTON", L"취소", tab, IDCANCEL, 364, 482, 100, 32);
    EnableWindow(Item(IdReset), g_f["custom"] == "1");
}

/************************************************
 설정 창의 메시지를 처리한다. Windows가 호출한다.
 @param w 창 핸들
 @param m 메시지 번호
 @param wp 메시지별 첫 번째 값
 @param lp 메시지별 두 번째 값
 @return 메시지별 처리 결과
************************************************/
LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDCANCEL) DestroyWindow(w);
        else if (id == IdSave || id == IDOK) { if (IsWindowEnabled(Item(IdSave))) Save(false); }
        else if (id == IdReset) Save(true);
        else if (HIWORD(wp) == BN_CLICKED && (id == IdDocument || id == IdPhoto) && !g_fill) Preset(id == IdPhoto);
        else if (id >= IdDraft && id <= IdHigh && !g_fill) {
            const LRESULT k = SendMessageW(Item(IdQuality), CB_GETCURSEL, 0, 0);
            FillQuality(k == CB_ERR ? 4 : (int)SendMessageW(Item(IdQuality), CB_GETITEMDATA, k, 0)); UpdateButtons();
        }
        return 0;
    }
    case WM_NOTIFY: {
        auto* n = (NMLISTVIEW*)lp;
        if (n->hdr.code == LVN_ITEMCHANGED && !g_fill && (n->uChanged & LVIF_STATE) && ((n->uNewState ^ n->uOldState) & LVIS_STATEIMAGEMASK)) {
            const int list = (int)n->hdr.idFrom; FillCombo(list, Chosen(list == IdSizes ? IdSize : IdType)); UpdateButtons();
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: SetBkMode((HDC)wp, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_CLOSE: DestroyWindow(w); return 0;
    case WM_DESTROY: g_w = nullptr; DeleteObject(g_font); DeleteObject(g_bold); if (g_owner) SetForegroundWindow(g_owner); return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}
}  // namespace

/**********************************************************************************
 열려 있는 설정 창을 구한다. 메시지 루프에서 Tab, Enter, Esc 키를 처리하는 데 쓴다.
 @return 창 핸들. 열려 있지 않으면 nullptr
**********************************************************************************/
HWND PrinterSettingsWindow() { return g_w; }

/**********************************************************************************************************
 프린터 설정 창을 연다. 서비스에서 기능과 현재 설정을 읽어 채우며, 실패하면 이유를 알리고 창을 열지 않는다.
 이미 다른 프린터의 설정 창이 열려 있으면 그 창을 앞으로 가져온다.
 @param inst 이 프로그램의 인스턴스 핸들
 @param owner 트레이 창
 @param servicePid 서비스의 프로세스 ID
 @param display 프린터의 표시 이름 (status.txt에 적힌 이름)
 @return 없음
**********************************************************************************************************/
void OpenPrinterSettings(HINSTANCE inst, HWND owner, DWORD servicePid, const std::wstring& display) {
    if (g_w) { SetForegroundWindow(g_w); return; }
    g_inst = inst; g_owner = owner; g_pid = servicePid; g_f.clear();
    std::wstring error; const std::string r = AskService(g_pid, "LIST", error);
    std::vector<Fields> all;
    for (size_t a = 0, e; (e = r.find('\n', a)) != r.npos; a = e + 1) {
        const std::string l = r.substr(a, e - a); const size_t q = l.find('=');
        if (q == l.npos) continue;
        if (l.compare(0, q, "id") == 0) all.emplace_back();
        if (!all.empty()) all.back()[l.substr(0, q)] = l.substr(q + 1);
    }
    for (auto& f : all) if (Wide(f["display"]) == display) g_f = f;
    if (g_f.empty()) {
        if (error.empty()) error = L"프린터를 찾지 못했습니다. 잠시 뒤 다시 시도해 주세요.";
        MessageBoxW(owner, error.c_str(), WIDEN(PRODUCT_NAME), MB_ICONWARNING);
        return;
    }
    g_sizes = Split(g_f["allsizes"]); g_types = Split(g_f["drivertypes"]);
    if (g_types.empty()) for (auto* t : {"stationery", "photographic", "photographic-glossy", "photographic-semi-gloss", "photographic-matte", "cardstock", "envelope", "labels"}) g_types.push_back(t);
    for (auto& t : Split(g_f["types"])) if (!Has(g_types, t)) g_types.push_back(t);

    static bool once = false;
    const wchar_t* const cls = WIDEN(PRODUCT_ID) L"PrinterSettings";
    if (!once) {
        INITCOMMONCONTROLSEX ic{sizeof ic, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES}; InitCommonControlsEx(&ic);
        WNDCLASSEXW wc{sizeof wc}; wc.lpfnWndProc = Proc; wc.hInstance = inst; wc.lpszClassName = cls;
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc); once = true;
    }
    g_dpi = (int)GetDpiForWindow(owner);
    auto font = [](int weight) { return CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Malgun Gothic"); };
    g_font = font(FW_NORMAL); g_bold = font(FW_BOLD);
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT rc{0, 0, MulDiv(480, g_dpi, 96), MulDiv(528, g_dpi, 96)}; AdjustWindowRectExForDpi(&rc, style, FALSE, 0, g_dpi);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT a = mi.rcWork;
    g_w = CreateWindowExW(WS_EX_CONTROLPARENT, cls, L"프린터 설정", style, std::max(a.left, (a.left + a.right - w) / 2), std::max(a.top, (a.top + a.bottom - h) / 2),
                          w, h, owner, nullptr, inst, nullptr);
    if (!g_w) { DeleteObject(g_font); DeleteObject(g_bold); return; }
    Build(); Show(g_f);
    ShowWindow(g_w, SW_SHOW); SetFocus(Item(Checked(IdDocument) ? IdDocument : Checked(IdPhoto) ? IdPhoto : IdBoth));
}
