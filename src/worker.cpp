// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/**********************************************************************************************
 파일: src/worker.cpp
 기능: 프린터 목록을 조회하고 문서를 실제로 인쇄한다.
       로그인한 사용자 권한으로 실행되는 작업 프로세스: 프린터 목록 조회와 인쇄(드라이버 호출).
       문서는 여기서 해석하지 않고 격리된 프로세스(render.cpp)에서 비트맵만 받아 온다.
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-25  MediaType(), MediaTypes(): 드라이버의 용지 종류를 표준 이름으로 조회
                    WorkerEnum(): 용지 종류 항목 추가
                    Print(): 고른 용지 종류와 초안 품질을 드라이버에 적용
**********************************************************************************************/
#include "common.h"
#include "product.h"
#include "render.h"

#include <winspool.h>

#include <algorithm>
#include <cmath>

/*********************************************************
 서비스에 전달할 줄 하나를 표준 출력에 쓰고 바로 내보낸다.
 @param s 보낼 내용 (UTF-8, 줄바꿈 제외)
 @return 없음
*********************************************************/
static void Out(const std::string& s) {
    std::string l = s + "\n";
    fwrite(l.data(), 1, l.size(), stdout);
    fflush(stdout);
}
/************************************************************
 탭으로 구분한 줄에 넣을 수 있게 제어 문자를 공백으로 바꾼다.
 @param w 원본 문자열. nullptr이어도 된다
 @return UTF-8 문자열
************************************************************/
static std::string Clean(const wchar_t* w) {
    std::string s = w ? ToUtf8(w) : "";
    for (char& c : s) if ((unsigned char)c < 32) c = ' ';
    return s;
}

/*************************************************
 프린터의 기본 인쇄 설정을 읽는다.
 @param h OpenPrinter로 연 핸들
 @param name 프린터 이름
 @return DEVMODEW로 바꿔 쓸 버퍼. 실패하면 빈 벡터
*************************************************/
static std::vector<uint8_t> DefaultDevMode(HANDLE h, const wchar_t* name) {
    LONG n = DocumentPropertiesW(nullptr, h, (LPWSTR)name, nullptr, nullptr, 0);
    if (n < (LONG)sizeof(DEVMODEW)) return {};
    std::vector<uint8_t> b(n + 1024);
    if (DocumentPropertiesW(nullptr, h, (LPWSTR)name, (DEVMODEW*)b.data(), nullptr, DM_OUT_BUFFER) != IDOK) return {};
    return b;
}

/*******************************************************************************************************
 드라이버의 용지 종류 이름을 표준 이름(PWG 5101.1)으로 바꾼다. 드라이버마다 이름이 달라 낱말로 짐작한다.
 @param name 드라이버가 표시하는 이름 (예: Epson Premium Glossy)
 @return 표준 이름. 알 수 없으면 빈 문자열
*******************************************************************************************************/
static std::string MediaType(const std::string& name) {
    static const struct { const char* word; const char* type; } map[] = {       // 앞에 있는 것을 먼저 찾는다
        {"envelope", "envelope"}, {"봉투", "envelope"}, {"label", "labels"}, {"라벨", "labels"}, {"레이블", "labels"},
        {"transparen", "transparency"}, {"ohp", "transparency"}, {"투명", "transparency"},
        {"semi-gloss", "photographic-semi-gloss"}, {"semi gloss", "photographic-semi-gloss"}, {"semigloss", "photographic-semi-gloss"},
        {"반광택", "photographic-semi-gloss"}, {"satin", "photographic-satin"}, {"luster", "photographic-satin"}, {"lustre", "photographic-satin"},
        {"matte", "photographic-matte"}, {"무광", "photographic-matte"},
        {"ultra gloss", "photographic-high-gloss"}, {"high gloss", "photographic-high-gloss"}, {"고광택", "photographic-high-gloss"},
        {"gloss", "photographic-glossy"}, {"광택", "photographic-glossy"}, {"photo", "photographic"}, {"사진", "photographic"}, {"포토", "photographic"},
        {"letterhead", "stationery-letterhead"}, {"레터헤드", "stationery-letterhead"}, {"recycl", "stationery-recycled"}, {"재생", "stationery-recycled"},
        {"bond", "stationery-bond"}, {"본드", "stationery-bond"}, {"cotton", "stationery-cotton"}, {"코튼", "stationery-cotton"},
        {"punch", "stationery-prepunched"}, {"천공", "stationery-prepunched"}, {"preprint", "stationery-preprinted"}, {"인쇄된", "stationery-preprinted"},
        {"card", "cardstock"}, {"카드", "cardstock"}, {"thick", "stationery-heavyweight"}, {"heavy", "stationery-heavyweight"}, {"두꺼운", "stationery-heavyweight"},
        {"thin", "stationery-lightweight"}, {"얇은", "stationery-lightweight"}, {"plain", "stationery"}, {"일반", "stationery"}, {"보통", "stationery"}};
    const std::string s = Lower(name);
    for (auto& m : map) if (s.find(m.word) != s.npos) return m.type;
    return "";
}
/**********************************************************************************************************
 드라이버가 지원하는 용지 종류를 구한다.
 @param name 프린터 이름
 @param port 프린터가 연결된 포트 이름
 @return (표준 이름, 드라이버의 번호) 목록. 같은 이름은 처음 것만 쓴다. 드라이버가 알려 주지 않으면 빈 벡터
**********************************************************************************************************/
static std::vector<std::pair<std::string, DWORD>> MediaTypes(const wchar_t* name, const wchar_t* port) {
    const int n = DeviceCapabilitiesW(name, port, DC_MEDIATYPES, nullptr, nullptr);
    if (n <= 0 || DeviceCapabilitiesW(name, port, DC_MEDIATYPENAMES, nullptr, nullptr) != n) return {};
    std::vector<DWORD> ids(n); std::vector<wchar_t> names((size_t)n * 64 + 1);
    DeviceCapabilitiesW(name, port, DC_MEDIATYPES, (LPWSTR)ids.data(), nullptr);
    DeviceCapabilitiesW(name, port, DC_MEDIATYPENAMES, names.data(), nullptr);
    std::vector<std::pair<std::string, DWORD>> r;
    for (int i = 0; i < n; ++i) {
        const wchar_t* s = &names[(size_t)i * 64];
        const std::string t = MediaType(ToUtf8(std::wstring(s, wcsnlen(s, 64))));
        if (!t.empty() && std::none_of(r.begin(), r.end(), [&](auto& x) { return x.first == t; })) r.push_back({t, ids[i]});
    }
    return r;
}

/****************************************************
 드라이버가 지원하는 용지 하나. id는 DMPAPER_ 값이다.
****************************************************/
struct Paper { WORD id; int w, h; };   // 0.1mm
/******************************************
 드라이버가 지원하는 용지 목록을 구한다.
 @param name 프린터 이름
 @param port 프린터가 연결된 포트 이름
 @return 용지 목록. 조회하지 못하면 빈 벡터
******************************************/
static std::vector<Paper> Papers(const wchar_t* name, const wchar_t* port) {
    int n = DeviceCapabilitiesW(name, port, DC_PAPERS, nullptr, nullptr);
    int m = DeviceCapabilitiesW(name, port, DC_PAPERSIZE, nullptr, nullptr);
    if (n <= 0 || m != n) return {};
    std::vector<WORD> ids(n); std::vector<POINT> sz(n);
    DeviceCapabilitiesW(name, port, DC_PAPERS, (LPWSTR)ids.data(), nullptr);
    DeviceCapabilitiesW(name, port, DC_PAPERSIZE, (LPWSTR)sz.data(), nullptr);
    std::vector<Paper> r;
    for (int i = 0; i < n; ++i) r.push_back({ids[i], (int)sz[i].x, (int)sz[i].y});
    return r;
}

/********************************************************************************************************
 프린터를 열어 정보를 읽어 두고, 범위를 벗어나면 닫는다. 만든 뒤 Info()가 nullptr이 아닌지 확인하고 쓴다.
********************************************************************************************************/
struct PrinterHandle {
    HANDLE h = nullptr;
    std::vector<uint8_t> info;
    /*********************************************************************
     프린터를 열고 PRINTER_INFO_2를 읽는다. 실패해도 예외를 던지지 않는다.
     @param name 프린터 이름
    *********************************************************************/
    explicit PrinterHandle(const std::wstring& name) {
        if (!OpenPrinterW((LPWSTR)name.c_str(), &h, nullptr)) { h = nullptr; return; }
        DWORD need = 0;
        GetPrinterW(h, 2, nullptr, 0, &need);
        if (!need) return;
        info.resize(need);
        if (!GetPrinterW(h, 2, info.data(), need, &need)) info.clear();
    }
    /****************
     프린터를 닫는다.
    ****************/
    ~PrinterHandle() { if (h) ClosePrinter(h); }
    /*************************************************************************
     읽어 둔 프린터 정보를 구한다.
     @return 객체가 살아 있는 동안 유효한 포인터. 열거나 읽지 못했으면 nullptr
    *************************************************************************/
    PRINTER_INFO_2W* Info() { return info.empty() ? nullptr : (PRINTER_INFO_2W*)info.data(); }
};

/*********************************************************************************************************************************************
 --worker-enum: 설치된 프린터를 표준 출력에 한 줄씩 쓴다. 항목은 탭으로 구분하고 마지막 줄은 "END"이다.
 항목 순서: P, 이름, 드라이버, 포트, 위치, 기본 여부, 컬러, 양면, dpi, 여백(좌, 상, 우, 하), 상태, 기본 용지 너비와 높이, 용지 목록, 용지 종류
 @return 0: 성공, 1: 프린터 목록을 조회하지 못함
*********************************************************************************************************************************************/
int WorkerEnum() {
    DWORD need = 0, cnt = 0;
    const DWORD fl = PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS;
    EnumPrintersW(fl, nullptr, 4, nullptr, 0, &need, &cnt);
    std::vector<uint8_t> buf(need + 1);
    if (!EnumPrintersW(fl, nullptr, 4, buf.data(), need, &need, &cnt)) {
        Out("ERR EnumPrinters " + std::to_string(GetLastError()));
        return 1;
    }
    wchar_t def[512] = L""; DWORD dn = 512;
    GetDefaultPrinterW(def, &dn);
    auto* list = (PRINTER_INFO_4W*)buf.data();
    for (DWORD i = 0; i < cnt; ++i) {
        std::wstring name = list[i].pPrinterName;
        PrinterHandle ph(name);
        auto* pi = ph.Info();
        if (!pi) continue;
        const wchar_t* port = pi->pPortName;
        auto cap = [&](WORD c) { return (int)DeviceCapabilitiesW(name.c_str(), port, c, nullptr, nullptr); };
        auto papers = Papers(name.c_str(), port);
        auto dmb = DefaultDevMode(ph.h, name.c_str());
        int dw = 0, dh = 0, dpi = 300, m[4] = {423, 423, 423, 423};
        if (!dmb.empty()) {
            auto* dm = (DEVMODEW*)dmb.data();
            for (auto& p : papers)
                if (dm->dmFields & DM_PAPERSIZE && p.id == dm->dmPaperSize) { dw = p.w; dh = p.h; break; }
            if (!dw && dm->dmFields & DM_PAPERWIDTH) { dw = dm->dmPaperWidth; dh = dm->dmPaperLength; }
            dm->dmFields |= DM_ORIENTATION; dm->dmOrientation = DMORIENT_PORTRAIT;
            if (HDC ic = CreateICW(L"WINSPOOL", name.c_str(), nullptr, dm)) {
                int lx = GetDeviceCaps(ic, LOGPIXELSX), ly = GetDeviceCaps(ic, LOGPIXELSY);
                if (lx > 0 && ly > 0) {
                    dpi = std::min(lx, ly);
                    int ox = GetDeviceCaps(ic, PHYSICALOFFSETX), oy = GetDeviceCaps(ic, PHYSICALOFFSETY);
                    m[0] = ox * 2540 / lx; m[1] = oy * 2540 / ly;
                    m[2] = (GetDeviceCaps(ic, PHYSICALWIDTH) - ox - GetDeviceCaps(ic, HORZRES)) * 2540 / lx;
                    m[3] = (GetDeviceCaps(ic, PHYSICALHEIGHT) - oy - GetDeviceCaps(ic, VERTRES)) * 2540 / ly;
                    for (int& x : m) x = std::clamp(x, 0, 2500);
                }
                DeleteDC(ic);
            }
        }
        std::string l = "P";
        auto add = [&](const std::string& s) { l += "\t" + s; };
        add(Clean(name.c_str())); add(Clean(pi->pDriverName)); add(Clean(port)); add(Clean(pi->pLocation));
        for (int v : {(int)(name == def), (int)(cap(DC_COLORDEVICE) == 1), (int)(cap(DC_DUPLEX) == 1), dpi,
                      m[0], m[1], m[2], m[3], (int)pi->Status, dw, dh})
            add(std::to_string(v));
        std::string sizes;
        for (auto& p : papers) sizes += std::to_string(p.w) + "x" + std::to_string(p.h) + " ";
        add(sizes);
        std::string types;
        for (auto& t : MediaTypes(name.c_str(), port)) types += t.first + " ";
        add(types);
        Out(l);
    }
    Out("END");
    return 0;
}

// ---------------------------------------------------------------- 인쇄

/********************************************************************
 --worker-print의 인쇄 옵션. WorkerPrint()가 "이름=값" 인자로 채운다.
********************************************************************/
struct Options {
    std::wstring printer, title = WIDEN(PRODUCT_NAME), format, sides = L"one-sided", scaling = L"auto", outFile;
    std::wstring type;      // 용지 종류(PWG 5101.1 이름). 비어 있으면 드라이버의 기본 설정을 따른다
    int w = 0, h = 0, copies = 1, quality = 4, maxDpi = 300;    // w,h: 0.01mm
    bool mono = false;
#ifdef _DEBUG
    std::wstring file;      // 디버깅 전용: 서버 없이 이 파일을 인쇄 (.vscode/launch.json)
    bool inProcess = false; // 디버깅 전용: 문서 해석 코드에 중단점을 걸 수 있게 같은 프로세스에서 실행
    bool dryRun = false;    // 테스트 전용: 드라이버에 적용된 설정만 출력하고 인쇄하지 않는다
#endif
};

/*************************************************************************************************
 용지 위에 놓을 위치와 크기(인쇄 가능 영역 기준 프린터 픽셀). rotate면 그림을 90도 돌린 뒤 놓는다.
*************************************************************************************************/
struct Layout { bool rotate; int x, y, w, h; };

/**********************************************************************
 프린터의 해상도와 용지 크기를 읽어 두고 페이지를 놓을 위치를 계산한다.
**********************************************************************/
struct Canvas {
    HDC dc; int dpiX, dpiY, physW, physH, offX, offY, prW, prH;
    /***********************************************************
     프린터에서 해상도, 용지 전체 크기, 인쇄 가능 영역을 읽는다.
     @param d 인쇄 설정이 적용된 프린터 DC
    ***********************************************************/
    explicit Canvas(HDC d) : dc(d) {
        auto g = [&](int i) { return GetDeviceCaps(d, i); };
        dpiX = std::max(1, g(LOGPIXELSX)); dpiY = std::max(1, g(LOGPIXELSY));
        offX = g(PHYSICALOFFSETX); offY = g(PHYSICALOFFSETY);
        prW = g(HORZRES); prH = g(VERTRES);
        physW = std::max(g(PHYSICALWIDTH), prW); physH = std::max(g(PHYSICALHEIGHT), prH);
    }
    /*********************************************************************************
     페이지를 용지 가운데에 놓을 위치와 크기를 계산한다. 방향이 다르면 회전한다.
     pw, ph: 문서 페이지 크기(인치). image면 해상도 정보가 무의미하므로 용지에 맞춘다.
     @param pw 페이지 너비(인치)
     @param ph 페이지 높이(인치)
     @param image 사진이면 true
     @param scaling IPP print-scaling 값: auto, auto-fit, fill, fit, none
     @return 계산한 위치와 크기
    *********************************************************************************/
    Layout Place(double pw, double ph, bool image, const std::wstring& scaling) const {
        double W = (double)physW / dpiX, H = (double)physH / dpiY;
        bool rot = (pw > ph * 1.02 && H > W * 1.02) || (ph > pw * 1.02 && W > H * 1.02);
        if (rot) std::swap(pw, ph);
        double aw = (double)prW / dpiX, ah = (double)prH / dpiY;
        bool same = fabs(pw - W) < W * 0.02 && fabs(ph - H) < H * 0.02;
        double fit = std::min(aw / pw, ah / ph), s = 1;
        bool full = false;      // true: 물리 용지 기준, false: 인쇄 가능 영역 기준
        if (scaling == L"fill") { s = std::max(W / pw, H / ph); full = true; }
        else if (scaling == L"none" || (same && !image)) full = true;
        else if (scaling == L"fit" || image) s = fit;
        else s = std::min(1.0, fit);
        double w = pw * s, h = ph * s;
        double x = full ? (W - w) / 2 - (double)offX / dpiX : (aw - w) / 2;
        double y = full ? (H - h) / 2 - (double)offY / dpiY : (ah - h) / 2;
        return {rot, (int)lround(x * dpiX), (int)lround(y * dpiY), std::max(1, (int)lround(w * dpiX)),
                std::max(1, (int)lround(h * dpiY))};
    }
};

/*************************************
 비트맵을 반시계 방향으로 90도 돌린다.
 @param b 돌릴 비트맵. 결과로 바뀐다
 @return 없음
*************************************/
static void Rotate90(Bitmap& b) {
    Bitmap r; r.w = b.h; r.h = b.w; r.px.resize(b.px.size());
    auto* s = (const uint32_t*)b.px.data(); auto* d = (uint32_t*)r.px.data();
    const int B = 64;           // 캐시 효율을 위해 블록 단위로 처리
    for (int by = 0; by < b.h; by += B)
        for (int bx = 0; bx < b.w; bx += B)
            for (int y = by; y < std::min(by + B, b.h); ++y)
                for (int x = bx; x < std::min(bx + B, b.w); ++x)
                    d[(size_t)(b.w - 1 - x) * r.w + y] = s[(size_t)y * b.w + x];
    b = std::move(r);
}

/**********************************************************************************
 비트맵을 용지의 정해진 위치에 그린다. StartPage()와 EndPage() 사이에서 호출한다.
 @param dc 프린터 DC
 @param b 그릴 비트맵. mono면 회색으로 바뀐다
 @param l 위치와 크기. rotate는 여기서 처리하지 않으므로 먼저 Rotate90()을 호출한다
 @param mono true면 흑백으로 인쇄한다
 @return 성공하면 true. 드라이버가 거부하면 false
**********************************************************************************/
static bool Blit(HDC dc, Bitmap& b, const Layout& l, bool mono) {
    if (mono)
        for (size_t i = 0; i + 3 < b.px.size(); i += 4) {
            uint8_t g = (uint8_t)((b.px[i] * 29 + b.px[i + 1] * 150 + b.px[i + 2] * 77) >> 8);
            b.px[i] = b.px[i + 1] = b.px[i + 2] = g;
        }
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    // 큰 비트맵을 한 번에 받지 못하는 드라이버가 있어 띠 단위로 전송
    const int band = std::max(1, 4'000'000 / (b.w * 4));
    for (int y = 0; y < b.h; y += band) {
        int n = std::min(band, b.h - y);
        int y0 = l.y + (int)((int64_t)y * l.h / b.h), y1 = l.y + (int)((int64_t)(y + n) * l.h / b.h);
        if (y1 <= y0) continue;
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), b.w, -n, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        if (StretchDIBits(dc, l.x, y0, l.w, y1 - y0, 0, 0, b.w, n, &b.px[(size_t)y * b.w * 4], &bi,
                          DIB_RGB_COLORS, SRCCOPY) == (int)GDI_ERROR)
            return false;
    }
    return true;
}

/****************************************************************************
 오류를 "ERR 내용 (코드)" 줄로 서비스에 알린다. return Fail(...) 형태로 쓴다.
 @param what 실패한 단계나 이유
 @param code Windows 오류 코드
 @return 항상 2 (작업 프로세스의 종료 코드)
****************************************************************************/
static int Fail(const std::string& what, DWORD code) {
    Out("ERR " + what + " (" + std::to_string(code) + ")");
    return 2;
}

/**********************************************************************************
 문서 오류를 "DOC" 줄과 "ERR" 줄로 서비스에 알린다.
 문서 자체가 잘못된 경우: 서버가 job-state-reasons에 document-format-error를 넣는다
 @param what 문서를 인쇄할 수 없는 이유
 @param code Windows 오류 코드. 없으면 0
 @return 항상 2 (작업 프로세스의 종료 코드)
**********************************************************************************/
static int FailDoc(const std::string& what, DWORD code = 0) {
    Out("DOC");
    return Fail(what, code);
}

/********************************************************************
 다음 페이지의 그림을 받는다. 문서가 잘못되었으면 DocumentError 예외
 문서 페이지를 받아 용지 위의 위치를 정한다. 페이지가 더 없으면 false
 @param r 문서를 해석하는 객체
 @param c 용지와 해상도 정보
 @param o 인쇄 옵션. scaling과 maxDpi를 쓴다
 @param bmp 그림을 받는다. 아직 회전하지 않은 상태이다
 @param l 위치와 크기를 받는다
 @return 페이지가 있으면 true, 더 없으면 false
********************************************************************/
static bool NextPage(Renderer& r, const Canvas& c, const Options& o, Bitmap& bmp, Layout& l) {
    double pw = 0, ph = 0; bool image = false, scalable = false;
    if (!r.Next(pw, ph, image, scalable)) return false;
    l = c.Place(pw, ph, image, o.scaling);
    double w = 0, h = 0;
    if (scalable) {
        const double k = std::min(1.0, (double)o.maxDpi / std::max(c.dpiX, c.dpiY));
        w = std::max(1.0, l.w * k); h = std::max(1.0, l.h * k);
        if (l.rotate) std::swap(w, h);
        const double lim = std::min(1.0, 16000.0 / std::max(w, h));     // GPU 텍스처 한계
        w = std::max(1.0, w * lim); h = std::max(1.0, h * lim);
    }
    r.Draw((uint32_t)lround(w), (uint32_t)lround(h), bmp);
    return true;
}

/******************************************************************************************
 표준 입력의 문서를 인쇄한다. 한 쪽을 마칠 때마다 "PAGE 번호", 모두 끝나면 "OK"를 출력한다.
 @param o 인쇄 옵션
 @return 0: 성공, 2: 실패. 문서 오류와 격리 실패는 예외로 알린다
******************************************************************************************/
static int Print(const Options& o) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    bool inProcess = false;
#ifdef _DEBUG
    inProcess = o.inProcess;
    if (!o.file.empty()) {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        in = CreateFileW(o.file.c_str(), GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, nullptr);
        if (in == INVALID_HANDLE_VALUE) return Fail("open file", GetLastError());
    }
#endif
    Renderer doc(in, inProcess);
    doc.Rewind();           // 여기서 문서를 연다. 열 수 없는 문서는 인쇄 작업을 만들기 전에 걸러진다

    PrinterHandle ph(o.printer);
    auto* pi = ph.Info();
    if (!pi) return Fail("OpenPrinter", GetLastError());
    auto dmb = DefaultDevMode(ph.h, o.printer.c_str());
    if (dmb.empty()) return Fail("DocumentProperties", GetLastError());
    auto* dm = (DEVMODEW*)dmb.data();
    dm->dmFields |= DM_ORIENTATION; dm->dmOrientation = DMORIENT_PORTRAIT;

    if (o.w > 0 && o.h > 0) {
        int w = (o.w + 5) / 10, h = (o.h + 5) / 10, best = 31;   // 3mm 이내에서 가장 가까운 용지
        dm->dmFields &= ~(DM_PAPERSIZE | DM_PAPERWIDTH | DM_PAPERLENGTH | DM_FORMNAME);
        for (auto& p : Papers(o.printer.c_str(), pi->pPortName)) {
            int d = std::min(abs(p.w - w) + abs(p.h - h), abs(p.w - h) + abs(p.h - w) + 1);
            if (d < best) { best = d; dm->dmPaperSize = (short)p.id; dm->dmFields |= DM_PAPERSIZE; }
        }
        if (best == 31) {
            dm->dmPaperSize = DMPAPER_USER; dm->dmPaperWidth = (short)w; dm->dmPaperLength = (short)h;
            dm->dmFields |= DM_PAPERSIZE | DM_PAPERWIDTH | DM_PAPERLENGTH;
        }
    }
    bool duplex = o.sides != L"one-sided" && DeviceCapabilitiesW(o.printer.c_str(), pi->pPortName, DC_DUPLEX, nullptr, nullptr) == 1;
    dm->dmFields |= DM_DUPLEX;
    dm->dmDuplex = !duplex ? DMDUP_SIMPLEX : o.sides == L"two-sided-short-edge" ? DMDUP_HORIZONTAL : DMDUP_VERTICAL;
    if (o.mono) { dm->dmFields |= DM_COLOR; dm->dmColor = DMCOLOR_MONOCHROME; }
    if (o.quality == 5) { dm->dmFields |= DM_PRINTQUALITY; dm->dmPrintQuality = DMRES_HIGH; }
    if (o.quality == 3) { dm->dmFields |= DM_PRINTQUALITY; dm->dmPrintQuality = DMRES_DRAFT; }
    if (!o.type.empty())
        for (auto& [type, id] : MediaTypes(o.printer.c_str(), pi->pPortName))
            if (type == ToUtf8(o.type)) { dm->dmFields |= DM_MEDIATYPE; dm->dmMediaType = id; }
    // 드라이버가 한 부씩 인쇄(collate)를 지원하면 맡기고, 아니면 문서를 반복 전송
    int maxCopies = (int)DeviceCapabilitiesW(o.printer.c_str(), pi->pPortName, DC_COPIES, nullptr, nullptr);
    bool drvCopies = o.copies > 1 && maxCopies >= o.copies &&
                     DeviceCapabilitiesW(o.printer.c_str(), pi->pPortName, DC_COLLATE, nullptr, nullptr) == 1;
    dm->dmFields |= DM_COPIES; dm->dmCopies = (short)(drvCopies ? o.copies : 1);
    if (drvCopies) { dm->dmFields |= DM_COLLATE; dm->dmCollate = DMCOLLATE_TRUE; }
    int loops = drvCopies ? 1 : o.copies;
    DocumentPropertiesW(nullptr, ph.h, (LPWSTR)o.printer.c_str(), dm, dm, DM_IN_BUFFER | DM_OUT_BUFFER);
#ifdef _DEBUG
    if (o.dryRun) {
        Out("DEVMODE type=" + std::to_string(dm->dmMediaType) + " quality=" + std::to_string(dm->dmPrintQuality) + " paper=" + std::to_string(dm->dmPaperSize) +
            " color=" + std::to_string(dm->dmColor) + " duplex=" + std::to_string(dm->dmDuplex));
        return 0;
    }
#endif

    HDC dc = CreateDCW(L"WINSPOOL", o.printer.c_str(), nullptr, dm);
    if (!dc) return Fail("CreateDC", GetLastError());
    /***************************************************************
     프린터 DC를 정리한다. doc이 true인 채로 끝나면 인쇄를 취소한다.
    ***************************************************************/
    struct DcGuard { HDC d; bool doc = false; ~DcGuard() { if (doc) AbortDoc(d); DeleteDC(d); } } guard{dc};
    Canvas canvas(dc);
    DOCINFOW di{sizeof di, o.title.c_str(), o.outFile.empty() ? nullptr : o.outFile.c_str(), nullptr, 0};
    if (StartDocW(dc, &di) <= 0) return Fail("StartDoc", GetLastError());
    guard.doc = true;

    int total = 0;
    for (int c = 0; c < loops; ++c) {
        int pages = 0;
        Bitmap bmp; Layout l{};
        for (doc.Rewind(); NextPage(doc, canvas, o, bmp, l);) {
            if (total >= kMaxPages) return FailDoc("too many pages");
            if (l.rotate) Rotate90(bmp);
            if (StartPage(dc) <= 0) return Fail("StartPage", GetLastError());
            if (!Blit(dc, bmp, l, o.mono)) return Fail("StretchDIBits", GetLastError());
            if (EndPage(dc) <= 0) return Fail("EndPage", GetLastError());
            ++pages; Out("PAGE " + std::to_string(++total));
        }
        if (!pages) return FailDoc("no pages");
        if (duplex && pages % 2 && c + 1 < loops) { StartPage(dc); EndPage(dc); }   // 다음 부는 새 장에서 시작
    }
    guard.doc = false;
    if (EndDoc(dc) <= 0) return Fail("EndDoc", GetLastError());
    Out("OK");
    return 0;
}

/********************************************************************************
 --worker-print: 옵션을 읽고 표준 입력의 문서를 인쇄한다. 모르는 옵션은 무시한다.
 @param argc 인자 수
 @param argv 명령줄 인자. argv[2]부터 "이름=값" 형식
 @return 0: 성공, 2: 실패. 이유는 표준 출력에 쓴다
********************************************************************************/
int WorkerPrint(int argc, wchar_t** argv) {
    Options o;
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i]; size_t e = a.find(L'=');
        if (e == a.npos) continue;
        std::wstring k = a.substr(0, e), v = a.substr(e + 1);
        if (k == L"printer") o.printer = v;
        else if (k == L"title") o.title = v;
        else if (k == L"sides") o.sides = v;
        else if (k == L"scaling") o.scaling = v;
        else if (k == L"out") o.outFile = v;
        else if (k == L"type") o.type = v;
        else if (k == L"w") o.w = _wtoi(v.c_str());
        else if (k == L"h") o.h = _wtoi(v.c_str());
        else if (k == L"copies") o.copies = std::clamp(_wtoi(v.c_str()), 1, 99);
        else if (k == L"quality") o.quality = _wtoi(v.c_str());
        else if (k == L"dpi") o.maxDpi = std::clamp(_wtoi(v.c_str()), 72, 1200);
        else if (k == L"mono") o.mono = v == L"1";
#ifdef _DEBUG
        else if (k == L"file") o.file = v;
        else if (k == L"inprocess") o.inProcess = v == L"1";
        else if (k == L"dryrun") o.dryRun = v == L"1";
        else if (k == L"breaksandbox") g_breakSandbox = true;
        else if (k == L"evil") g_rendererArgs = L" evil " + std::to_wstring(_wtoi(v.c_str()));
#endif
    }
    try { return Print(o); }
    catch (const DocumentError& e) { return FailDoc(Clean(ToWide(e.what()).c_str())); }
    catch (const std::exception& e) { return Fail(e.what(), GetLastError()); }
}
