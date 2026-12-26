// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/**********************************************************************************************************************
 파일: src/server.cpp
 기능: 휴대폰의 인쇄 요청을 받는 서버.
       HTTP + IPP 서버, 작업 대기열, 프린터 목록 관리 (RFC 8011, PWG 5100.x)
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-26  PrinterAttrs(), Urf(): 프린터별 설정에 따라 종류, 용지, 품질, 해상도 필드를 다르게 알림
                    LoadPrinters(): 설정 적용과 광고를 Publish()로 분리
                    SettingsRequest(), PipeLoop(): 트레이에서 설정을 조회하고 바꾸는 기능 추가
                    NewJob(), PrintJob(): 용지 종류와 해상도를 작업에 적용
                    NewJob(), CloseJob(), ReleaseHeld(), HeldLoop(): 허용하지 않은 기기의 작업을 보류하고 허용하면 인쇄
                    DeviceRequest(): 트레이에서 기기를 허용, 거부, 관리하는 기능 추가
                    HandleIpp(): 작업의 소유자를 IP 대신 MAC으로 확인 (MAC을 모르면 IP)
**********************************************************************************************************************/
#include "server.h"

#include "ipp.h"
#include "mdns.h"
#include "control.h"
#include "devices.h"
#include "product.h"
#include "settings.h"

#include <iphlpapi.h>
#include <sddl.h>
#include <winspool.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <memory>
#include <set>
#include <sstream>
#include <thread>

using ipp::Attr;
using ipp::Attrs;

namespace {
/*****************************************************************************************************************
 공유하는 프린터 하나의 정보. display는 휴대폰에 보이는 이름, id는 URI에 쓰는 값, status는 PRINTER_STATUS_ 값이다.
*****************************************************************************************************************/
struct Printer {
    std::string name, driver, port, location, display, id, uuid;
    bool isDefault = false, color = false, duplex = false;
    int dpi = 300, margin[4]{}, status = 0;                 // margin: 좌,상,우,하 (0.01mm)
    std::pair<int, int> defMedia{21000, 29700};             // 0.01mm
    std::vector<std::pair<int, int>> media;
    std::vector<std::string> driverTypes;                   // 드라이버가 바꿀 수 있는 용지 종류. 알 수 없으면 비어 있음
    PrinterSettings set;                                    // 트레이에서 정한 설정
};

// ------------------------------------------------------------ 자원 제한
constexpr int kMaxConns = 64, kMaxConnsPerPeer = 16;
constexpr int kMaxJobs = 100, kMaxJobsPerPeer = 32;             // 끝나지 않은 작업 수
constexpr int kMaxAsks = 10, kMaxHeldPerDevice = 3;           // 허용을 기다리는 기기 수, 기기당 보류 작업 수
constexpr ULONGLONG kAskAgainMs = 30000;                      // 인쇄와 취소를 반복하는 기기는 이 시간 안에 다시 알리지 않는다
constexpr long long kMaxHeldMb = 512;                         // 보류 중인 문서 전체의 최대 크기
constexpr ULONGLONG kIdleMs = 60000, kHeaderMs = 30000;         // 요청 사이의 대기, 요청 줄과 헤더 전체
constexpr ULONGLONG kBodyWindowMs = 60000, kBodyMaxMs = 2 * 3600 * 1000;
constexpr size_t kBodyWindowBytes = 16 * 1024;                  // 본문은 60초마다 이만큼은 와야 한다

// 다른 기기에 보여 줄 제목과 사용자 이름
const char* const kPrivateJobName = "Print Job"; const char* const kPrivateUserName = "anonymous";

/*****************************************************************************************
 작업 상태. 값은 IPP job-state와 같다 (RFC 8011 5.3.7절). Canceled 이상이면 끝난 작업이다.
*****************************************************************************************/
enum JobState { Pending = 3, Held = 4, Processing = 5, Canceled = 7, Aborted = 8, Completed = 9 };
/**********************************************************************************************************************
 인쇄 작업 하나. NewJob()으로 만들고 JobPtr로 공유한다. atomic이 아닌 멤버 중 접수 뒤에 바뀌는 것은 g_mx를 잡고 다룬다.
**********************************************************************************************************************/
struct Job {
    int id = 0;
    std::string printerId, printerName, name, user, lang, format, sides, scaling, color, type, error;
    Device from;                // 보낸 기기. 요청의 사용자 이름은 위조할 수 있어 소유자 확인에 쓰지 않는다
    int ask = 0;                // 0이 아니면 기기 허용을 기다리는 보류 작업. 값은 대기 항목 번호 (state는 Pending)
    ULONGLONG heldAt = 0;       // 보류를 시작한 시각
    int copies = 1, quality = 4, dpi = 300, w = 0, h = 0;
    std::atomic<int> state{Pending}, pages{0};
    std::atomic<bool> cancel{false}, docError{false};
    bool open = false;          // Create-Job 이후 문서를 더 받을 수 있는 상태
    bool uploading = false;     // 문서 데이터를 받는 중
    bool hasDoc = false;
    bool queued = false;        // 대기열에 넣었는지. 두 번 넣지 않게 한다
    std::atomic<long long> bytes{0};
    ULONGLONG created = 0, touched = 0, started = 0, ended = 0;
    std::wstring file;
};
using JobPtr = std::shared_ptr<Job>;

Config g_cfg;
std::mutex g_mx;
std::vector<Printer> g_printers;
std::mutex g_pubMx;                             // g_found와 g_settings를 보호. g_mx보다 먼저 잡는다
std::vector<Printer> g_found;                   // 마지막으로 조회한 공유 프린터 (설정을 적용하기 전)
std::map<std::string, PrinterSettings> g_settings;      // Windows 프린터 이름별 설정
std::vector<JobPtr> g_jobs;
/***********************************************************************
 프린터의 마지막 설정과 상태, 그것이 바뀐 시각(printer-up-time 기준 초).
***********************************************************************/
struct Changes { std::string config, state; int configTime = 1, stateTime = 1; };
std::map<std::string, Changes> g_changes;       // 프린터별 마지막 설정/상태 변경 시각
int g_nextJob = 1, g_nextAsk = 1;               // g_mx로 보호
std::map<std::string, std::pair<int, ULONGLONG>> g_dropped;     // 답하기 전에 기기가 스스로 취소한 대기 항목의 번호와 시각 (g_mx로 보호)
std::atomic<int> g_askSeq{0};                   // 대기 항목이 바뀔 때마다 늘어난다. 트레이가 다시 조회할 때를 안다
std::condition_variable g_cv;
std::map<std::string, std::deque<JobPtr>> g_queues;
std::vector<std::thread> g_threads;
std::mutex g_connMx;
std::map<std::string, int> g_connsBy;           // 기기별 연결 수 (g_connMx로 보호)
int g_conns = 0;
std::atomic<bool> g_enabled{true};
std::mutex g_statusMx;
std::string g_portError, g_saveError;            // g_statusMx로 보호
std::atomic<bool> g_searched{false};        // 시작 후 첫 프린터 조회가 끝났는지
std::atomic<SOCKET> g_listen = INVALID_SOCKET;
HANDLE g_refresh = nullptr, g_toggle = nullptr;
const ULONGLONG g_t0 = GetTickCount64();

/************************************************
 시각을 서비스 시작 후 지난 초로 바꾼다.
 @param t GetTickCount64() 값
 @return 1 이상의 초 (IPP의 printer-up-time 기준)
************************************************/
int Secs(ULONGLONG t) { return t < g_t0 ? 1 : (int)((t - g_t0) / 1000) + 1; }
/********************************************
 현재 시각을 서비스 시작 후 지난 초로 구한다.
 @return printer-up-time 값
********************************************/
int Now() { return Secs(GetTickCount64()); }

// ------------------------------------------------------------ 용지 이름 (PWG 5101.1)
/*****************************
 표준 용지 하나의 이름과 크기.
*****************************/
struct KnownMedia { const char* name; int w, h; };          // 0.01mm
const KnownMedia kMedia[] = {
    {"iso_a4_210x297mm", 21000, 29700}, {"na_letter_8.5x11in", 21590, 27940}, {"na_legal_8.5x14in", 21590, 35560},
    {"iso_a3_297x420mm", 29700, 42000}, {"iso_a5_148x210mm", 14800, 21000}, {"iso_a6_105x148mm", 10500, 14800},
    {"jis_b5_182x257mm", 18200, 25700}, {"jis_b4_257x364mm", 25700, 36400}, {"iso_b5_176x250mm", 17600, 25000},
    {"na_ledger_11x17in", 27940, 43180}, {"na_executive_7.25x10.5in", 18415, 26670},
    {"na_invoice_5.5x8.5in", 13970, 21590}, {"na_foolscap_8.5x13in", 21590, 33020},
    {"na_index-4x6_4x6in", 10160, 15240}, {"na_5x7_5x7in", 12700, 17780}, {"oe_photo-l_3.5x5in", 8890, 12700},
    {"jpn_hagaki_100x148mm", 10000, 14800}, {"na_govt-letter_8x10in", 20320, 25400},
    {"na_number-10_4.125x9.5in", 10477, 24130}, {"iso_dl_110x220mm", 11000, 22000},
    {"iso_c5_162x229mm", 16200, 22900}, {"iso_c6_114x162mm", 11400, 16200}, {"na_monarch_3.875x7.5in", 9842, 19050},
};
/******************************************
 크기가 1mm 이내로 같은 표준 용지를 찾는다.
 @param w 너비 (0.01mm)
 @param h 높이 (0.01mm)
 @return 표준 용지의 포인터. 없으면 nullptr
******************************************/
const KnownMedia* Known(int w, int h) {
    for (auto& m : kMedia) if (abs(m.w - w) <= 100 && abs(m.h - h) <= 100) return &m;
    return nullptr;
}
/*************************************************************************************
 용지 크기를 IPP 용지 이름으로 바꾼다.
 @param m 너비와 높이 (0.01mm)
 @return 표준 이름(예: iso_a4_210x297mm). 표준 용지가 아니면 custom_으로 시작하는 이름
*************************************************************************************/
std::string MediaName(std::pair<int, int> m) {
    if (auto* k = Known(m.first, m.second)) return k->name;
    auto mm = [](int v) {
        char b[32]; snprintf(b, sizeof b, v % 100 ? "%.1f" : "%.0f", v / 100.0);
        return std::string(b);
    };
    std::string d = mm(m.first) + "x" + mm(m.second) + "mm";
    return "custom_" + d + "_" + d;
}
/*************************************************************************************
 IPP 용지 이름 끝의 크기를 읽는다.
 @param n 용지 이름
 @param w 너비(0.01mm)를 받는다
 @param h 높이(0.01mm)를 받는다
 @return 성공하면 true. 형식이 다르거나 크기가 지나치면 false이고 w, h는 바뀌지 않는다
*************************************************************************************/
bool ParseMedia(const std::string& n, int& w, int& h) {     // ..._210x297mm / ..._8.5x11in
    size_t u = n.rfind('_');
    if (u == n.npos) return false;
    double a = 0, b = 0; char unit[3]{};
    if (sscanf_s(n.c_str() + u + 1, "%lfx%lf%2s", &a, &b, unit, 3u) != 3) return false;
    double k = !strcmp(unit, "in") ? 2540 : 100;
    if (!(a > 0 && b > 0 && a * k < 200000 && b * k < 200000)) return false;
    w = (int)(a * k + .5); h = (int)(b * k + .5);
    return true;
}

Attrs PrinterAttrs(const Printer& p, const std::string& host);

// ------------------------------------------------------------ 프린터 목록
/*********************************************************************
 종이로 인쇄하지 않는 가상 프린터(PDF, 팩스, OneNote 등)인지 확인한다.
 @param p 프린터
 @return 가상 프린터면 true
*********************************************************************/
bool Virtual(const Printer& p) {
    std::string port = Lower(p.port), all = Lower(p.name + " " + p.driver);
    for (auto* x : {"nul:", "portprompt:", "file:", "xpsport:"}) if (port == x) return true;
    for (auto* x : {"fax", "팩스", "pdf", "onenote", "xps document"}) if (all.find(x) != all.npos) return true;
    return false;
}
/**********************************************************
 설정(include, exclude)에 따라 이 프린터를 공유할지 정한다.
 @param p 프린터
 @return 공유하면 true
**********************************************************/
bool Shared(const Printer& p) {
    auto in = [&](const std::vector<std::string>& v) {
        std::string s = Lower(p.name), t = s.substr(s.rfind('\\') + 1);
        return std::any_of(v.begin(), v.end(), [&](auto& x) { return x == s || x == t; });
    };
    if (in(g_cfg.exclude)) return false;
    return g_cfg.include.empty() ? !Virtual(p) : in(g_cfg.include);
}

/*****************************************
 글자가 깨지지 않게 UTF-8 문자열을 자른다.
 @param s 원본 문자열
 @param n 최대 바이트 수
 @return n바이트 이하의 문자열
*****************************************/
std::string CutUtf8(std::string s, size_t n) {
    if (s.size() <= n) return s;
    while (n && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

// printer-device-id 속성에 쓰는 IEEE 1284 장치 ID
const char* const kMfg = "Windows"; const char* const kCmd = "PDF,URF,PWGRaster,JPEG";
/***********************************************
 장치 ID의 모델 이름을 만든다.
 @param p 프린터
 @return 구분 문자를 공백으로 바꾼 드라이버 이름
***********************************************/
std::string Mdl(const Printer& p) {
    std::string s = p.driver;
    for (char& c : s) if (c == ';' || c == ':') c = ' ';    // 장치 ID의 구분 문자
    return s;
}

/************************************************
 이 프린터가 받는 URF 형식의 기능 목록을 만든다.
 @param p 프린터
 @return 쉼표로 구분한 목록 (TXT 레코드의 URF 값)
************************************************/
std::string Urf(const Printer& p) {
    std::string s = "V1.4,CP99,W8,";
    if (p.color) s += "SRGB24,";
    std::string q; for (int x : p.set.qualities) q += (q.empty() ? "PQ" : "-") + std::to_string(x);
    return s + (p.set.hires ? "RS300-600" : "RS300") + ",DM1,FN3,MT1-2,OB10," + q;
}

/*************************************************************************************************
 조회한 프린터에 설정을 적용해 공유 목록과 mDNS 광고를 갱신한다. g_pubMx를 잡은 상태에서 호출한다.
 @return 없음
*************************************************************************************************/
void Publish() {
    std::vector<Printer> v = g_found; std::vector<MdnsService> adv;
    const std::string host = HostName();
    for (auto& p : v) {
        if (auto it = g_settings.find(p.name); it != g_settings.end()) p.set = it->second;
        std::vector<std::string> names; for (auto& m : p.media) names.push_back(MediaName(m));
        p.set.Fit(names, MediaName(p.defMedia));
        p.color = p.color && p.set.color; p.duplex = p.duplex && p.set.duplex;
        for (auto& m : p.media) if (MediaName(m) == p.set.size) { p.defMedia = m; break; }
        adv.push_back({p.display, g_cfg.port, {
            // 키: PWG 5100.14 표 3. txtvers는 RFC 6763 6.7절
            "txtvers=1", "rp=ipp/print/" + p.id, "ty=" + p.driver,
            "note=" + (p.location.empty() ? host : p.location),
            "adminurl=http://{host}.local:" + std::to_string(g_cfg.port) + "/",
            "pdl=application/pdf,image/urf,image/pwg-raster,image/jpeg", "URF=" + Urf(p), "UUID=" + p.uuid,
            std::string("Color=") + (p.color ? "T" : "F"), std::string("Duplex=") + (p.duplex ? "T" : "F"),
            "Copies=T", std::string("PaperMax=") + PaperMax(p.media)}});
    }
    {
        std::lock_guard lk(g_mx);
        bool changed = v.size() != g_printers.size();
        for (size_t i = 0; !changed && i < v.size(); ++i) changed = v[i].name != g_printers[i].name;
        g_printers = v;
        if (changed) {
            Log("공유 프린터 %d대", (int)v.size());
            for (auto& p : v) Log("  - %s%s", p.name.c_str(), p.isDefault ? " (기본)" : "");
        }
    }
    MdnsUpdate(adv);
    for (auto& p : v) PrinterAttrs(p, "localhost");     // 변경 시각 갱신
}

/*************************************************************************************************************
 작업 프로세스로 프린터 목록을 조회해 g_printers와 mDNS 광고를 갱신한다. 조회하지 못하면 지금 목록을 유지한다.
 @return 없음
*************************************************************************************************************/
void LoadPrinters() {
    std::vector<Printer> v; bool end = false; DWORD code = 0;
    RunWorker({L"--worker-enum"}, nullptr, [&](const std::string& l) {
        if (l == "END") { end = true; return; }
        if (l.rfind("P\t", 0)) { Log("프린터 조회: %s", l.c_str()); return; }
        std::vector<std::string> f; size_t a = 0;
        for (size_t b; (b = l.find('\t', a)) != l.npos; a = b + 1) f.push_back(l.substr(a, b - a));
        f.push_back(l.substr(a));
        if (f.size() < 17) return;
        auto n = [&](int i) { return atoi(f[i].c_str()); };
        Printer p;
        p.name = f[1]; p.driver = f[2]; p.port = f[3]; p.location = f[4];
        p.isDefault = n(5) != 0; p.color = n(6) != 0; p.duplex = n(7) != 0; p.dpi = n(8);
        for (int i = 0; i < 4; ++i) p.margin[i] = n(9 + i);
        p.status = n(13);
        std::vector<std::pair<int, int>> custom;
        std::stringstream ss(f[16]); std::string x;
        while (ss >> x) {
            int w = 0, h = 0;
            if (sscanf_s(x.c_str(), "%dx%d", &w, &h) != 2 || w < 100 || h < 100 || w > 20000 || h > 20000) continue;
            std::pair m{w * 10, h * 10};
            auto* k = Known(m.first, m.second);
            if (!k && Known(m.second, m.first)) continue;   // "A4 가로" 같은 중복 항목
            if (k) m = {k->w, k->h};
            auto& to = k ? p.media : custom;
            if (std::find(to.begin(), to.end(), m) == to.end()) to.push_back(m);
        }
        if (custom.size() > 40) custom.resize(40);
        p.media.insert(p.media.end(), custom.begin(), custom.end());
        if (p.media.empty()) p.media.push_back({21000, 29700});
        std::pair d{n(14) * 10, n(15) * 10};
        if (auto* k = Known(d.first, d.second)) d = {k->w, k->h};
        p.defMedia = std::find(p.media.begin(), p.media.end(), d) != p.media.end() ? d : p.media[0];
        if (f.size() > 17) for (auto& t : Words(f[17])) if (KnownMediaType(t)) p.driverTypes.push_back(t);
        if (Shared(p)) v.push_back(p);
    }, 60000, nullptr, code);
    if (!end) { if (!g_stop) Log("프린터 목록을 가져오지 못해 이전 목록을 유지합니다"); return; }

    std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.isDefault > b.isDefault; });
    std::set<std::string> used;
    const std::string host = HostName();
    for (auto& p : v) {
        std::string base = p.name.substr(p.name.rfind('\\') + 1), suffix = " @ " + host;
        for (int k = 1;; ++k) {
            std::string sfx = k == 1 ? suffix : " (" + std::to_string(k) + ")" + suffix;
            p.display = CutUtf8(base, sfx.size() < 50 ? 63 - sfx.size() : 13) + CutUtf8(sfx, 50);
            if (used.insert(Lower(p.display)).second) break;
        }
        uint64_t h1 = Fnv64(host + "|" + p.name), h2 = Fnv64(p.name, h1 ^ 0x9E3779B97F4A7C15ull);
        char b[64];
        snprintf(b, sizeof b, "%08x", (unsigned)h1); p.id = b;
        snprintf(b, sizeof b, "%08x-%04x-8%03x-%04x-%012llx", (unsigned)(h1 >> 32), (unsigned)(h1 >> 16 & 0xFFFF),
                 (unsigned)(h1 & 0xFFF), (unsigned)(h2 >> 48 & 0x3FFF) | 0x8000, h2 & 0xFFFFFFFFFFFFull);
        p.uuid = b;
    }
    std::lock_guard lk(g_pubMx);
    g_found = v;
    Publish();
}

/************************************************************************************************
 현재 상태와 프린터 목록을 데이터 폴더의 status.txt에 쓴다. 상태가 바뀔 때마다 호출한다.
 알림 영역 프로그램(HomePrintTray)이 읽는 현재 상태. 폴더 권한상 일반 사용자는 읽기만 할 수 있다.
 @return 없음
************************************************************************************************/
void WriteStatus() {
    std::lock_guard sl(g_statusMx);
    const bool on = g_enabled, open = g_listen != INVALID_SOCKET;
    std::string s = "pid=" + std::to_string(GetCurrentProcessId()) + "\nstate=" +
        (on ? open ? "on" : g_portError.empty() ? "starting" : "error" : open ? "stopping" : "off") +
        "\nport=" + std::to_string(g_cfg.port) + "\nerror=" + (on && !g_portError.empty() ? g_portError : g_saveError) +
        "\nsearched=" + (g_searched ? "1" : "0") + "\n";
    {
        std::lock_guard lk(g_mx);
        s += "asks=" + std::to_string(g_askSeq) + "\n";
        for (auto& p : g_printers) s += "printer=" + p.display + (p.isDefault ? "\tdefault" : "") + "\n";
    }
    std::wstring f = g_cfg.dir + L"\\status.txt", t = f + L".tmp";
    HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr);
    CloseHandle(h);
    for (int i = 0; i < 10 && !MoveFileExW(t.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING); ++i) Sleep(20);
}

/***************************************************************************************
 요청 경로에 해당하는 프린터를 찾는다. 경로에 ID가 없으면 첫 번째(기본) 프린터를 고른다.
 @param path HTTP 요청 경로 (예: /ipp/print/1a2b3c4d)
 @param out 찾은 프린터의 복사본을 받는다
 @return 찾았으면 true
***************************************************************************************/
bool FindPrinter(const std::string& path, Printer& out) {
    std::lock_guard lk(g_mx);
    std::string id = path.substr(path.rfind('/') + 1);
    for (auto& p : g_printers) if (p.id == id) { out = p; return true; }
    if ((path == "/ipp/print" || path == "/ipp/print/" || path == "/") && !g_printers.empty()) {
        out = g_printers[0];
        return true;
    }
    return false;
}

// ------------------------------------------------------------ 작업 처리
/**********************************************************************************************************
 대기 중인 작업을 작업 프로세스로 인쇄하고 결과를 기록한다. 끝날 때까지 돌아오지 않으며 스풀 파일을 지운다.
 @param j 인쇄할 작업
 @return 없음
**********************************************************************************************************/
void PrintJob(const JobPtr& j) {
    {
        std::lock_guard lk(g_mx);
        if (j->state != Pending || j->ask) return;      // 대기 중에 취소됨 (스풀 파일은 취소할 때 삭제)
        j->state = Processing; j->started = GetTickCount64();
    }
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE f = CreateFileW(j->file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, &sa, OPEN_EXISTING, 0, nullptr);
    std::string err; bool ok = false; DWORD code = 0;
    if (f == INVALID_HANDLE_VALUE) err = "cannot open spool file";
    else {
        auto kv = [](const wchar_t* k, const std::string& v) { return std::wstring(k) + L"=" + ToWide(v); };
        std::vector<std::wstring> a{L"--worker-print", kv(L"printer", j->printerName), kv(L"title", j->name),
            kv(L"sides", j->sides), kv(L"scaling", j->scaling), kv(L"w", std::to_string(j->w)),
            kv(L"h", std::to_string(j->h)), kv(L"copies", std::to_string(j->copies)),
            kv(L"quality", std::to_string(j->quality)), kv(L"dpi", std::to_string(j->dpi)),
            kv(L"mono", j->color == "monochrome" ? "1" : "0")};
        if (!j->type.empty()) a.push_back(kv(L"type", j->type));
        if (!g_cfg.outDir.empty()) a.push_back(L"out=" + g_cfg.outDir + L"\\job" + std::to_wstring(j->id) + L".pdf");
        bool ran = RunWorker(a, f, [&](const std::string& l) {
            if (l.rfind("PAGE ", 0) == 0) j->pages = atoi(l.c_str() + 5);
            else if (l == "OK") ok = true;
            else if (l == "DOC") j->docError = true;
            else if (l.rfind("ERR ", 0) == 0) err = l.substr(4);
        }, 15 * 60 * 1000, &j->cancel, code);
        if (!ran && err.empty()) err = "worker terminated";
        else if (!ok && err.empty()) err = "worker exited with code " + std::to_string(code);
        CloseHandle(f);
    }
    if (!DeleteFileW(j->file.c_str())) Log("작업 %d 스풀 파일 삭제 실패 (%lu)", j->id, GetLastError());
    {
        std::lock_guard lk(g_mx);
        j->ended = GetTickCount64();
        // 취소를 수락했다면 그 사이 인쇄가 끝났더라도 canceled로 끝낸다 (RFC 8011 표 4)
        j->state = j->cancel ? Canceled : ok ? Completed : Aborted;
        j->error = j->state == Aborted ? err : "";
    }
    if (j->state == Completed) Log("작업 %d 완료: %d페이지", j->id, (int)j->pages);
    else Log("작업 %d %s: %s", j->id, j->cancel ? "취소됨" : "실패", err.c_str());
}

/*****************************************************************************************
 프린터 하나의 대기열을 처리하는 스레드. g_stop이 true가 될 때까지 작업을 차례로 인쇄한다.
 @param pid 프린터 ID (Printer::id)
 @return 없음
*****************************************************************************************/
void QueueThread(std::string pid) {     // 프린터마다 하나씩: 접수 순서를 지키고 느린 프린터가 다른 프린터를 막지 않게 함
    std::unique_lock lk(g_mx);
    for (;;) {
        g_cv.wait(lk, [&] { return g_stop || !g_queues[pid].empty(); });
        if (g_stop) return;
        JobPtr j = g_queues[pid].front(); g_queues[pid].pop_front();
        lk.unlock();
        PrintJob(j);
        lk.lock();
    }
}

/*************************************************************************
 작업을 프린터의 대기열에 넣는다. 그 프린터의 첫 작업이면 스레드도 만든다.
 @param j 문서를 모두 받은 작업
 @return 없음
*************************************************************************/
void Enqueue(const JobPtr& j) {
    std::lock_guard lk(g_mx);
    if (g_stop) return;
    if (!g_queues.count(j->printerId)) {
        g_queues[j->printerId];
        g_threads.emplace_back(QueueThread, j->printerId);
    }
    g_queues[j->printerId].push_back(j);
    g_cv.notify_all();
}

/*********************************************************************************
 요청의 속성으로 새 작업을 만들어 목록에 넣는다. 문서는 아직 받지 않은 상태이다.
 허용하지 않은 기기의 작업이면 보류 상태로 만들고 트레이에 알린다.
 @param p 인쇄할 프린터
 @param rq 작업을 만드는 IPP 요청
 @param from 보낸 기기
 @param why 만들지 못했을 때의 IPP 상태 코드를 받는다
 @return 만든 작업. 기기를 구분할 수 없거나 끝나지 않은 작업이 너무 많으면 nullptr
*********************************************************************************/
JobPtr NewJob(const Printer& p, const ipp::Request& rq, const Device& from, uint16_t& why) {
    auto j = std::make_shared<Job>();
    j->printerId = p.id; j->printerName = p.name; j->from = from;
    j->name = CutUtf8(rq.Str("job-name", rq.Str("document-name", PRODUCT_NAME)), 200);
    for (char& c : j->name) if ((unsigned char)c < 32) c = ' ';
    j->user = CutUtf8(rq.Str("requesting-user-name", "anonymous"), 100);
    j->lang = CutUtf8(rq.Str("attributes-natural-language", "en"), 63);
    j->sides = p.duplex ? rq.Str("sides", "one-sided") : "one-sided";
    j->scaling = rq.Str("print-scaling", "auto");
    j->color = rq.Str("print-color-mode", p.color ? "auto" : "monochrome");
    j->copies = std::clamp(rq.Int("copies", 1), 1, 99);
    j->quality = rq.Int("print-quality", p.set.quality);
    j->dpi = p.set.hires && j->quality == 5 ? std::max(g_cfg.maxDpi, 600) : g_cfg.maxDpi;
    if (p.set.custom) j->type = p.set.type;     // 설정한 적이 없는 프린터는 드라이버의 기본 용지 종류를 바꾸지 않는다
    j->created = GetTickCount64();
    if (auto* mc = rq.Find("media-col")) {
        auto& m = mc->values[0].members;
        if (auto* mt = ipp::Find(m, "media-type"); mt && p.set.custom) j->type = mt->values[0].data;
        if (auto* ms = ipp::Find(m, "media-size")) {
            auto *x = ipp::Find(ms->values[0].members, "x-dimension"), *y = ipp::Find(ms->values[0].members, "y-dimension");
            if (x && y) { j->w = ipp::ToInt(x->values[0]); j->h = ipp::ToInt(y->values[0]); }
        } else if (auto* mn = ipp::Find(m, "media-size-name")) ParseMedia(mn->values[0].data, j->w, j->h);
    }
    if (!j->w) ParseMedia(rq.Str("media"), j->w, j->h);
    if (j->w < 100 || j->h < 100 || j->w > 200000 || j->h > 200000) { j->w = p.defMedia.first; j->h = p.defMedia.second; }
    std::lock_guard lk(g_mx);
    why = 0x0507;       // server-error-busy
    TouchDevice(from);
    // 여기서 확인하고 같은 잠금 안에서 목록에 넣으므로, 동시에 허용해도 보류된 채 남는 작업이 없다
    if (!DeviceAllowed(from)) {
        if (from.mac.empty()) { why = 0x0403; Log("기기를 구분할 수 없어 인쇄를 거절했습니다 (%s)", from.ip.c_str()); return nullptr; }
        int held = 0; std::set<int> asks;
        for (auto& x : g_jobs) if (x->ask && x->state < Canceled) { asks.insert(x->ask); if (x->from.mac == from.mac) { ++held; j->ask = x->ask; } }
        if (held >= kMaxHeldPerDevice || (!held && asks.size() >= kMaxAsks)) return nullptr;
        std::erase_if(g_dropped, [](auto& x) { return GetTickCount64() - x.second.second > kAskAgainMs; });
        if (auto d = g_dropped.find(from.mac); !held && d != g_dropped.end()) { j->ask = d->second.first; g_dropped.erase(d); }     // 같은 번호면 트레이가 다시 알리지 않는다
        else if (!held) { j->ask = g_nextAsk++; Log("새 기기 허용 대기: %s (%s)", MaskMac(from.mac).c_str(), from.ip.c_str()); }
        j->heldAt = GetTickCount64(); ++g_askSeq;
    } else {
        int all = 0, own = 0;
        for (auto& x : g_jobs) if (!x->ask && x->state < Canceled) { ++all; own += x->from.ip == from.ip; }
        if (all >= kMaxJobs || own >= kMaxJobsPerPeer) return nullptr;
    }
    j->id = g_nextJob++;
    j->file = g_cfg.dir + L"\\spool\\" + std::to_wstring(j->id) + L".dat";
    g_jobs.push_back(j);
    for (size_t k = 0; g_jobs.size() > 100 && k < g_jobs.size();)
        if (g_jobs[k]->state >= Canceled) g_jobs.erase(g_jobs.begin() + k); else ++k;
    return j;
}

// ------------------------------------------------------------ HTTP
/*******************************************************************************************************************
 HTTP 연결 하나의 수신 버퍼와 제한 시간. 읽기 전에 Limit()이나 LimitBody()로 제한 시간을 정한다. 소켓은 닫지 않는다.
*******************************************************************************************************************/
struct Conn {
    SOCKET s; std::string buf; size_t pos = 0;
    ULONGLONG until = 0;                    // 이때까지 받지 못하면 끊는다
    bool body = false; ULONGLONG bodyEnd = 0; size_t got = 0;       // 본문: until까지 kBodyWindowBytes 이상
    /*****************************************
     요청 줄과 헤더를 읽을 제한 시간을 정한다.
     @param ms 지금부터의 시간(ms)
     @return 없음
    *****************************************/
    void Limit(ULONGLONG ms) { until = GetTickCount64() + ms; body = false; }
    /**********************************************************************
     본문을 읽을 제한을 정한다. 전체 시간과 함께 최소 전송 속도도 적용한다.
     @return 없음
    **********************************************************************/
    void LimitBody() { bodyEnd = GetTickCount64() + kBodyMaxMs; Limit(kBodyWindowMs); body = true; got = 0; }
    /*****************************************************************
     소켓에서 데이터를 더 받아 버퍼에 넣는다.
     @return 받았으면 true. 상대가 닫았거나 제한 시간이 지났으면 false
    *****************************************************************/
    bool Fill() {
        buf.erase(0, pos); pos = 0;
        const ULONGLONG now = GetTickCount64();
        if (now >= until) return false;
        const DWORD to = (DWORD)(until - now);      // 1 이상이므로 무한 대기가 되지 않는다
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof to);
        char b[65536]; int n = recv(s, b, sizeof b, 0);
        if (n <= 0) return false;
        if (body && (got += n) >= kBodyWindowBytes) {
            got = 0; until = std::min(GetTickCount64() + kBodyWindowMs, bodyEnd);
        }
        buf.append(b, n);
        return true;
    }
    /*****************************************************
     버퍼에 있는 만큼 읽는다. 비어 있으면 한 번 더 받는다.
     @param p 받을 버퍼
     @param n 최대 바이트 수
     @return 읽은 바이트 수. 0이면 연결이 끝남
    *****************************************************/
    size_t Some(void* p, size_t n) {
        if (pos == buf.size() && !Fill()) return 0;
        n = std::min(n, buf.size() - pos);
        memcpy(p, buf.data() + pos, n); pos += n;
        return n;
    }
    /**********************************************************************
     한 줄을 읽는다.
     @param l 줄바꿈을 뺀 내용을 받는다
     @param max 허용하는 최대 길이
     @param needCr true면 줄 끝이 CRLF여야 한다
     @return 성공하면 true. 연결이 끝났거나 너무 길거나 형식이 다르면 false
    **********************************************************************/
    bool Line(std::string& l, size_t max = 16384, bool needCr = false) {
        for (;;) {
            size_t e = buf.find('\n', pos);
            if (e != buf.npos) {
                l = buf.substr(pos, e - pos); pos = e + 1;
                bool cr = !l.empty() && l.back() == '\r';
                if (cr) l.pop_back();
                return cr || !needCr;
            }
            if (buf.size() - pos > max || !Fill()) return false;
        }
    }
    /**************************
     데이터를 모두 보낸다.
     @param d 보낼 데이터
     @return 모두 보냈으면 true
    **************************/
    bool Send(const std::string& d) {
        for (size_t o = 0; o < d.size();) {
            int n = send(s, d.data() + o, (int)std::min<size_t>(d.size() - o, 1 << 20), 0);
            if (n <= 0) return false;
            o += n;
        }
        return true;
    }
};

/**************************************************************************************************************************
 HTTP 요청 본문을 읽는다. chunked 전송이면 조각을 이어서 돌려준다. 다 읽었으면 done, 형식이 잘못되었으면 bad가 true가 된다.
 사용법: Body{연결, chunked인지, 본문 길이(chunked면 0)}
**************************************************************************************************************************/
struct Body {
    Conn& c; bool chunked; long long left; bool done = false, bad = false, first = true;
    int ahead = -1;                           // HasData()가 미리 읽은 1바이트
    /**********************************************************************************
     본문에 읽을 데이터가 남아 있는지 확인한다. 읽은 바이트는 다음 Some()에서 돌려준다.
     @return 데이터가 있으면 true. 끝났거나 오류면 false
    **********************************************************************************/
    bool HasData() {
        char x;
        if (ahead < 0 && Some(&x, 1)) ahead = (unsigned char)x;
        return ahead >= 0;
    }
    /************************
     본문을 있는 만큼 읽는다.
     @param p 받을 버퍼
     @param n 최대 바이트 수
     @return 읽은 바이트 수
    ************************/
    size_t Some(void* p, size_t n) {          // 0 = 본문 끝 또는 오류(bad)
        if (ahead >= 0 && n) { *(char*)p = (char)ahead; ahead = -1; return 1; }
        if (done || bad) return 0;
        if (chunked && left == 0) {
            // chunk = 1*HEXDIG [ BWS ";" 확장 ] CRLF 데이터 CRLF (RFC 9112 7.1절)
            std::string l; char crlf[2];
            if (!first && (c.Some(crlf, 1) != 1 || c.Some(crlf + 1, 1) != 1 || crlf[0] != '\r' || crlf[1] != '\n')) { bad = true; return 0; }
            first = false;
            if (!c.Line(l, 4096, true)) { bad = true; return 0; }
            size_t hex = std::min(l.find_first_not_of("0123456789abcdefABCDEF"), l.size());
            size_t rest = l.find_first_not_of(" \t", hex);
            if (!hex || hex > 15 || (hex < l.size() && (rest == l.npos || l[rest] != ';'))) { bad = true; return 0; }
            left = strtoll(l.substr(0, hex).c_str(), nullptr, 16);
            if (!left) {
                bool ok; int trailers = 0;
                while ((ok = c.Line(l)) && !l.empty() && ++trailers < 100) {}
                (ok && l.empty() ? done : bad) = true;
                return 0;
            }
        }
        if (!chunked && left == 0) { done = true; return 0; }
        size_t r = c.Some(p, (size_t)std::min<long long>((long long)n, left));
        if (!r) { bad = true; return 0; }
        left -= r;
        return r;
    }
    /*********************************
     본문에서 정확히 n바이트를 읽는다.
     @param p 받을 버퍼
     @param n 읽을 바이트 수
     @return 모두 읽었으면 true
    *********************************/
    bool Exact(void* p, size_t n) {
        for (size_t o = 0; o < n;) { size_t r = Some((char*)p + o, n - o); if (!r) return false; o += r; }
        return true;
    }
    /*******************************************************************************************
     남은 본문을 버린다. 같은 연결에서 다음 요청을 받기 전에 호출한다.
     @return 끝까지 버렸으면 true. 4MB를 넘거나 형식이 잘못되었으면 false이며 연결을 닫아야 한다
    *******************************************************************************************/
    bool Drain() {
        std::vector<char> b(65536); long long t = 0;
        while (size_t got = Some(b.data(), b.size())) if ((t += got) > 4'000'000) return false;
        return !bad;
    }
};

/*********************************************************************************************
 작업의 접수를 마감한다.
 문서 접수를 끝내고 인쇄 대기열로 보낸다. 문서가 하나도 없으면 인쇄할 것이 없으므로 바로 완료.
 @param j 마감할 작업
 @return 없음
*********************************************************************************************/
void CloseJob(const JobPtr& j) {
    {
        std::lock_guard lk(g_mx);
        j->open = false;
        if (j->state != Pending || j->queued) return;       // 접수가 끝나는 순간 허용되어 이미 대기열에 들어갔을 수 있다
        if (!j->hasDoc) { j->state = Completed; j->ended = GetTickCount64(); if (j->ask) ++g_askSeq; return; }
        if (j->ask) return;         // 기기를 허용하면 ReleaseHeld()가 대기열에 넣는다
        j->queued = true;
    }
    Enqueue(j);
}

/********************************************************************************************************************
 끝나지 않은 작업의 문서 크기 합계가 한도를 넘었는지 확인한다. 보류 작업은 따로 세어 다른 기기의 몫을 쓰지 않게 한다.
 @param held true면 보류 작업, false면 나머지 작업
 @return 보류 작업은 kMaxHeldMb, 나머지는 max_spool_mb를 넘었으면 true
********************************************************************************************************************/
bool SpoolFull(bool held) {
    std::lock_guard lk(g_mx);
    long long t = 0;
    for (auto& x : g_jobs) if (x->state < Canceled && (x->ask != 0) == held) t += x->bytes;
    return t > (held ? std::min<long long>(kMaxHeldMb, g_cfg.maxSpoolMb) : g_cfg.maxSpoolMb) << 20;
}
/**********************************************************
 스풀 폴더가 있는 디스크의 여유 공간이 부족한지 확인한다.
 @return min_free_mb보다 적으면 true. 조회하지 못하면 false
**********************************************************/
bool DiskLow() {
    ULARGE_INTEGER a;
    return GetDiskFreeSpaceExW((g_cfg.dir + L"\\spool").c_str(), &a, nullptr, nullptr) && a.QuadPart < (ULONGLONG)g_cfg.minFreeMb << 20;
}

/************************************************************
 문서를 받아 스풀 파일에 저장한다. 실패하면 파일을 지운다.
 0: 성공, 아니면 IPP 상태 코드
 @param body 읽을 본문. 문서 데이터의 시작 위치에 있어야 한다
 @param j 문서를 받을 작업. bytes에 받은 크기를 기록한다
************************************************************/
uint16_t Receive(Body& body, const JobPtr& j) {
    HANDLE f = CreateFileW(j->file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("스풀 파일 생성 실패 (%lu)", GetLastError()); return 0x0500; }
    std::vector<char> b(1 << 18); long long total = 0, next = 0; uint16_t rc = 0;
    while (size_t n = body.Some(b.data(), b.size())) {
        DWORD w;
        if ((total += n) > (long long)g_cfg.maxJobMb << 20) { rc = 0x0408; break; }   // request-entity-too-large
        j->bytes = total;
        if (total >= next) {
            next = total + (1 << 20);
            if (j->state != Pending) { rc = 0x0404; break; }    // 받는 동안 취소됨
            bool held; { std::lock_guard lk(g_mx); held = j->ask != 0; }
            if (SpoolFull(held)) { rc = 0x0507; break; }            // server-error-busy
            if (DiskLow()) { rc = 0x0505; break; }              // server-error-temporary-error (디스크 부족)
        }
        if (!WriteFile(f, b.data(), (DWORD)n, &w, nullptr) || w != n) { rc = 0x0505; break; }
    }
    CloseHandle(f);
    if (!rc && (body.bad || !total)) rc = 0x0400;
    if (rc) DeleteFileW(j->file.c_str());
    j->bytes = total;
    return rc;
}

// ------------------------------------------------------------ IPP 속성
const std::vector<std::string> kFormats{"application/pdf", "image/urf", "image/pwg-raster", "image/jpeg", "application/octet-stream"};
const std::vector<int> kOps{0x02, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0A, 0x0B, 0x3B};

// 이 프린터가 받는 작업 템플릿 속성. 값은 PrinterAttrs의 "이름-supported"와 비교한다.
const std::vector<std::string> kTemplate{"copies", "finishings", "media", "media-col", "output-bin",
    "print-color-mode", "print-content-optimize", "print-quality", "print-rendering-intent", "print-scaling",
    "printer-resolution", "sides"};
const std::set<std::string> kOperationAttrs{"attributes-charset", "attributes-natural-language", "printer-uri", "job-uri", "job-id",
    "requesting-user-name", "requesting-user-uri", "job-name", "ipp-attribute-fidelity", "document-name", "document-format",
    "compression", "last-document",
    "job-k-octets", "job-impressions", "job-media-sheets"};     // 크기 힌트: 지원하지 않으면 무시 (RFC 8011 4.2.1.1절)

/*********************************************************************
 용지 하나를 나타내는 media-col 구성원을 만든다. type은 용지 종류이다.
 @param p 프린터. 여백을 쓴다
 @param m 용지의 너비와 높이 (0.01mm)
 @param type 용지 종류 (예: stationery)
 @return 구성원 속성 목록
*********************************************************************/
Attrs MediaCol(const Printer& p, std::pair<int, int> m, const std::string& type) {
    return {ipp::Col("media-size", {{ipp::Int("x-dimension", {m.first}), ipp::Int("y-dimension", {m.second})}}),
            ipp::Int("media-left-margin", {p.margin[0]}), ipp::Int("media-top-margin", {p.margin[1]}),
            ipp::Int("media-right-margin", {p.margin[2]}), ipp::Int("media-bottom-margin", {p.margin[3]}),
            ipp::Kw("media-source", {"auto"}), ipp::Kw("media-type", {type})};
}

/*******************************************************************************
 프린터의 모든 IPP 속성을 만든다. 상태나 설정이 달라졌으면 변경 시각도 갱신한다.
 @param p 프린터
 @param host 응답 URI에 넣을 "이름:포트"
 @return 속성 목록. 요청한 것만 보내려면 Filter()를 거친다
*******************************************************************************/
Attrs PrinterAttrs(const Printer& p, const std::string& host) {
    using namespace ipp;
    const std::string uri = "ipp://" + host + "/ipp/print/" + p.id;
    std::vector<std::string> names; std::vector<Attrs> sizes, db, ready;
    for (auto& m : p.media) {
        names.push_back(MediaName(m));
        sizes.push_back({ipp::Int("x-dimension", {m.first}), ipp::Int("y-dimension", {m.second})});
        const std::string n = MediaName(m);
        const bool loaded = std::find(p.set.sizes.begin(), p.set.sizes.end(), n) != p.set.sizes.end();
        for (auto& t : p.set.types) {       // 들어 있는 크기는 모든 종류와 묶고, 나머지는 기본 종류로만 알린다
            if (loaded) ready.push_back(MediaCol(p, m, t));
            if (loaded || t == p.set.type) db.push_back(MediaCol(p, m, t));
        }
    }
    std::vector<std::string> reasons;
    if (p.status & PRINTER_STATUS_PAPER_OUT) reasons.push_back("media-empty-error");
    if (p.status & PRINTER_STATUS_PAPER_JAM) reasons.push_back("media-jam-error");
    if (p.status & PRINTER_STATUS_DOOR_OPEN) reasons.push_back("door-open-error");
    if (p.status & PRINTER_STATUS_NO_TONER) reasons.push_back("toner-empty-error");
    if (p.status & PRINTER_STATUS_TONER_LOW) reasons.push_back("toner-low-warning");
    if (p.status & PRINTER_STATUS_OFFLINE) reasons.push_back("offline-error");
    if (p.status & PRINTER_STATUS_PAUSED) reasons.push_back("paused");
    if (reasons.empty()) reasons.push_back("none");
    // 심각도 접미사가 없는 이유는 none을 빼고 error로 간주되므로 stopped여야 한다 (RFC 8011 5.4.12절)
    auto ends = [](const std::string& s, const char* e) { return s.size() >= strlen(e) && !s.compare(s.size() - strlen(e), strlen(e), e); };
    const bool stopped = std::any_of(reasons.begin(), reasons.end(), [&](auto& r) {
        return r != "none" && !ends(r, "-warning") && !ends(r, "-report");
    });
    int queued = 0; bool busy = false;
    {
        std::lock_guard lk(g_mx);
        for (auto& j : g_jobs) if (j->printerId == p.id && j->state < Canceled) { ++queued; busy |= j->state == Processing; }
    }
    // 이전 조회와 달라졌으면 변경 시각을 현재 printer-up-time으로 갱신 (PWG 5100.13 6.6.4절)
    const int state = stopped ? 5 : busy ? 4 : 3;
    const std::string dnsName = MdnsName(p.display);
    Changes ch;
    {
        std::string cfg = p.display + "|" + dnsName + "|" + p.driver + "|" + p.location + "|" + (p.color ? "c" : "-") + (p.duplex ? "d" : "-");
        for (int m : p.margin) cfg += "|" + std::to_string(m);
        for (auto& n : names) cfg += "|" + n;
        cfg += "|" + MediaName(p.defMedia) + "|" + p.set.Text();
        std::string st = std::to_string(state);
        for (auto& r : reasons) st += "|" + r;
        std::lock_guard lk(g_mx);
        Changes& c = g_changes[p.id];
        if (c.config != cfg) { c.config = cfg; c.configTime = Now(); }
        if (c.state != st) { c.state = st; c.stateTime = Now(); }
        ch = c;
    }
    std::vector<std::string> colors{"monochrome"}, sides{"one-sided"}, urf;
    // IPP Everywhere 선언 보류. PWG 5100.14의 필수 항목을 모두 구현하고 확인한 뒤에만 다시 켤 것
    // (기준: Docs/pwg5100.14-ipp-everywhere.pdf). 켤 때는 "none"을 빼고(PWG 5100.13 6.5.4절: 함께 쓸 수 없음),
    // src/mdns.cpp의 kPrint(_print 하위 유형)도 반드시 함께 켜야 한다.
    // const std::vector<std::string> features{"ipp-everywhere"};
    const std::vector<std::string> features{"none"};
    std::vector<std::string> kind{p.set.kind};
    if (p.set.kind == "both") kind = {"document", "photo"};
    std::vector<int> dpis{300};
    if (p.set.hires) dpis.push_back(600);
    if (p.color) colors.insert(colors.begin(), {"auto", "color"});
    if (p.duplex) sides.insert(sides.end(), {"two-sided-long-edge", "two-sided-short-edge"});
    { std::stringstream ss(Urf(p)); std::string x; while (std::getline(ss, x, ',')) urf.push_back(x); }
    const std::string up = p.color ? "auto" : "monochrome";
    std::vector<int> margins[4];
    for (int i = 0; i < 4; ++i) margins[i] = {p.margin[i]};
    return {
        Str(Uri, "printer-uri-supported", {uri}), Kw("uri-security-supported", {"none"}),
        Kw("uri-authentication-supported", {"none"}),
        Str(Name, "printer-name", {p.display}), Str(Text, "printer-info", {p.display}),
        Str(Text, "printer-location", {p.location}), Str(Text, "printer-make-and-model", {p.driver}),
        Str(Text, "printer-organization", {""}), Str(Text, "printer-organizational-unit", {""}),
        Str(Text, "printer-device-id", {std::string("MFG:") + kMfg + ";MDL:" + Mdl(p) + ";CMD:" + kCmd + ";"}),
        Str(Uri, "printer-more-info", {"http://" + host + "/"}), Str(Uri, "printer-uuid", {"urn:uuid:" + p.uuid}),
        None("printer-geo-location", Unknown), Str(Name, "printer-dns-sd-name", {dnsName}),
        ipp::Int("printer-state", {state}, ipp::Enum),
        Kw("printer-state-reasons", reasons), Str(Text, "printer-state-message", {""}),
        ipp::Int("printer-state-change-time", {ch.stateTime}), ipp::Int("printer-config-change-time", {ch.configTime}),
        ipp::Int("printer-up-time", {Now()}), Date("printer-current-time"),
        Bool("printer-is-accepting-jobs", true), ipp::Int("queued-job-count", {queued}),
        Kw("printer-kind", kind),
        Kw("ipp-versions-supported", {"1.1", "2.0"}), Kw("ipp-features-supported", features),
        ipp::Int("operations-supported", kOps, ipp::Enum),
        Str(Charset, "charset-configured", {"utf-8"}), Str(Charset, "charset-supported", {"utf-8"}),
        Str(Language, "natural-language-configured", {"en"}),
        Str(Language, "generated-natural-language-supported", {"en"}),
        Str(MimeType, "document-format-default", {"application/octet-stream"}),
        Str(MimeType, "document-format-supported", kFormats),
        Str(MimeType, "document-format-preferred", {"application/pdf"}),
        Kw("compression-supported", {"none"}), Kw("pdl-override-supported", {"attempted"}),
        Bool("multiple-document-jobs-supported", false), ipp::Int("multiple-operation-time-out", {120}),
        Kw("multiple-operation-time-out-action", {"process-job"}), Bool("job-ids-supported", false),
        Kw("which-jobs-supported", {"completed", "not-completed"}),
        Kw("job-creation-attributes-supported", kTemplate),
        Bool("color-supported", p.color), ipp::Int("pages-per-minute", {20}),
        ipp::Int("copies-default", {1}), RangeOf("copies-supported", 1, 99),
        ipp::Int("finishings-default", {3}, ipp::Enum), ipp::Int("finishings-supported", {3}, ipp::Enum),
        Kw("media-default", {MediaName(p.defMedia)}), Kw("media-supported", names), Kw("media-ready", p.set.sizes),
        Kw("media-col-supported", {"media-size", "media-left-margin", "media-top-margin", "media-right-margin",
            "media-bottom-margin", "media-source", "media-type"}),
        Col("media-col-default", {MediaCol(p, p.defMedia, p.set.type)}), Col("media-col-ready", ready),
        Col("media-size-supported", sizes), Col("media-col-database", db),
        ipp::Int("media-left-margin-supported", margins[0]), ipp::Int("media-top-margin-supported", margins[1]),
        ipp::Int("media-right-margin-supported", margins[2]), ipp::Int("media-bottom-margin-supported", margins[3]),
        Kw("media-source-supported", {"auto"}), Kw("media-type-supported", p.set.types),
        Kw("output-bin-default", {"face-down"}), Kw("output-bin-supported", {"face-down"}),
        Kw("overrides-supported", {"none"}), Bool("page-ranges-supported", false),
        Kw("print-color-mode-default", {up}), Kw("print-color-mode-supported", colors),
        Kw("print-content-optimize-default", {"auto"}), Kw("print-content-optimize-supported", {"auto"}),
        ipp::Int("print-quality-default", {p.set.quality}, ipp::Enum), ipp::Int("print-quality-supported", p.set.qualities, ipp::Enum),
        Kw("print-rendering-intent-default", {"auto"}), Kw("print-rendering-intent-supported", {"auto"}),
        Kw("print-scaling-default", {"auto"}), Kw("print-scaling-supported", {"auto", "auto-fit", "fill", "fit", "none"}),
        Res("printer-resolution-default", {300}), Res("printer-resolution-supported", dpis),
        Kw("sides-default", {"one-sided"}), Kw("sides-supported", sides),
        Res("pwg-raster-document-resolution-supported", dpis),
        Kw("pwg-raster-document-sheet-back", {"normal"}),
        Kw("pwg-raster-document-type-supported", p.color ? std::vector<std::string>{"sgray_8", "srgb_8"}
                                                         : std::vector<std::string>{"sgray_8"}),
        Kw("urf-supported", urf),
    };
}

/*******************************************************************************
 작업의 IPP 속성을 만든다.
 own이 아니면 문서 제목과 사용자 이름을 숨긴다 (RFC 8011 9.3절의 개인 정보 보호)
 @param j 작업
 @param host 응답 URI에 넣을 "이름:포트"
 @param own 요청한 기기가 작업을 보낸 기기이면 true
 @return 속성 목록
*******************************************************************************/
Attrs JobAttrs(const JobPtr& j, const std::string& host, bool own) {
    using namespace ipp;
    std::string err; int st;
    {
        std::lock_guard lk(g_mx);
        err = j->error; st = j->state;
        if (st == Pending && j->ask) { st = Held; err = "Waiting for approval on the PC"; }
    }
    std::vector<std::string> why{"none"};
    if ((st == Pending || st == Held) && (j->open || j->uploading)) why = {"job-incoming"};
    if (st == Held) {           // 권한 있는 사람의 확인을 기다림 (PWG 5100.16 8.1절)
        if (why[0] == "none") why.clear();
        why.push_back("job-held-for-review");
    }
    if (st == Processing) {
        why = {"job-printing"};
        if (j->cancel) why.push_back("processing-to-stop-point");
    }
    else if (st == Canceled) why = {"job-canceled-by-user"};
    else if (st == Aborted) {
        why = {"aborted-by-system"};
        if (j->docError) why.push_back("document-format-error");
    }
    else if (st == Completed) why = {"job-completed-successfully"};
    auto tm = [](const char* n, ULONGLONG t) { return t ? ipp::Int(n, {Secs(t)}) : None(n); };
    return {
        Str(Charset, "attributes-charset", {"utf-8"}), Str(Language, "attributes-natural-language", {j->lang}),
        Str(Uri, "job-uri", {"ipp://" + host + "/ipp/print/" + j->printerId + "/job/" + std::to_string(j->id)}),
        ipp::Int("job-id", {j->id}), ipp::Int("job-state", {st}, ipp::Enum), Kw("job-state-reasons", why),
        Str(Text, "job-state-message", {CutUtf8(err, 200)}),
        Str(Uri, "job-printer-uri", {"ipp://" + host + "/ipp/print/" + j->printerId}),
        Str(Name, "job-name", {own ? j->name : kPrivateJobName}), Str(Name, "job-originating-user-name", {own ? j->user : kPrivateUserName}),
        ipp::Int("job-k-octets", {(int)((j->bytes + 1023) / 1024)}),
        ipp::Int("job-impressions-completed", {(int)j->pages}), ipp::Int("job-media-sheets-completed", {(int)j->pages}),
        ipp::Int("job-printer-up-time", {Now()}), tm("time-at-creation", j->created),
        tm("time-at-processing", j->started), tm("time-at-completed", j->ended),
    };
}

/***********************************************************************
 요청한 속성만 남긴다.
 requested-attributes 필터. 그룹 이름이 오면 전체를 보낸다(표준상 허용).
 @param rq requested-attributes가 들어 있을 수 있는 요청
 @param all 전체 속성
 @param def 요청에 지정이 없을 때 보낼 속성 이름. 비어 있으면 전체
 @return 보낼 속성
***********************************************************************/
Attrs Filter(const ipp::Request& rq, Attrs all, const std::set<std::string>& def) {
    std::set<std::string> want = def;
    if (auto* r = rq.Find("requested-attributes")) { want.clear(); for (auto& v : r->values) want.insert(v.data); }
    bool everything = want.empty();
    for (auto* g : {"all", "printer-description", "job-template", "job-description"}) everything |= want.count(g) > 0;
    std::erase_if(all, [&](auto& a) {
        if (a.name == "media-col-database") return !want.count(a.name);     // PWG 5100.7: 명시적으로 요청할 때만
        return !everything && !want.count(a.name);
    });
    return all;
}

/*************************************************************************************
 프린터가 이 용지를 지원하는지 확인한다. 가로와 세로가 바뀐 것도 지원하는 것으로 본다.
 @param p 프린터
 @param w 너비 (0.01mm)
 @param h 높이 (0.01mm)
 @return 1mm 이내로 맞는 용지가 있으면 true
*************************************************************************************/
bool SupportsMedia(const Printer& p, int w, int h) {
    return std::any_of(p.media.begin(), p.media.end(), [&](auto& m) {
        return (abs(m.first - w) <= 100 && abs(m.second - h) <= 100) || (abs(m.first - h) <= 100 && abs(m.second - w) <= 100);
    });
}
/*************************************************************
 값이 "이름-supported" 속성의 목록이나 범위에 있는지 확인한다.
 @param all PrinterAttrs()의 결과
 @param name 속성 이름 ("-supported" 제외)
 @param v 확인할 값
 @return 지원하면 true
*************************************************************/
bool SupportsValue(const Attrs& all, const std::string& name, const ipp::Value& v) {
    auto* s = ipp::Find(all, (name + "-supported").c_str());
    if (!s) return false;
    if (s->values[0].tag == ipp::Range) {
        ipp::Value lo{ipp::Integer, s->values[0].data.substr(0, 4), {}}, hi{ipp::Integer, s->values[0].data.substr(4), {}};
        return v.tag == ipp::Integer && v.data.size() == 4 && ipp::ToInt(v) >= ipp::ToInt(lo) && ipp::ToInt(v) <= ipp::ToInt(hi);
    }
    return std::any_of(s->values.begin(), s->values.end(), [&](auto& x) { return x.tag == v.tag && x.data == v.data; });
}

/*****************************************************************
 media-col의 구성원을 지원하는 것과 아닌 것으로 나눈다.
 media-col에서 지원하지 않는 구성원만 떼어 낸다 (RFC 8011 4.1.7절)
 @param p 프린터
 @param all PrinterAttrs()의 결과
 @param members 구성원 목록. 지원하는 것만 남는다
 @return 지원하지 않는 구성원
*****************************************************************/
Attrs SplitMediaCol(const Printer& p, const Attrs& all, Attrs& members) {
    Attrs bad, good;
    for (auto& m : members) {
        if (m.values.empty()) continue;
        bool ok = false, known = true;
        const ipp::Value& v = m.values[0];
        if (m.name == "media-size") {
            auto *x = ipp::Find(v.members, "x-dimension"), *y = ipp::Find(v.members, "y-dimension");
            ok = x && y && SupportsMedia(p, ipp::ToInt(x->values[0]), ipp::ToInt(y->values[0]));
        } else if (m.name == "media-size-name") {
            int w = 0, h = 0;
            ok = ParseMedia(v.data, w, h) && SupportsMedia(p, w, h);
        } else if (ipp::Find(all, (m.name + "-supported").c_str()) && m.name.rfind("media-", 0) == 0) ok = SupportsValue(all, m.name, v);
        else known = false;
        if (ok) good.push_back(m);
        else if (known) bad.push_back(m);
        else bad.push_back({m.name, {{ipp::Unsupported, "", {}}}});
    }
    members = good;
    return bad;
}

/*****************************************************************************
 요청의 속성을 프린터가 지원하는 범위로 정리한다. 작업을 만들기 전에 호출한다.
 지원하지 않는 속성과 값을 요청에서 제거하고 모아서 돌려준다
 @param rq 정리할 요청. 지원하지 않는 값이 빠진다
 @param p 프린터
 @param host PrinterAttrs()에 넘길 "이름:포트"
 @return unsupported-attributes 그룹으로 보낼 속성. 없으면 빈 목록
*****************************************************************************/
Attrs TakeUnsupported(ipp::Request& rq, const Printer& p, const std::string& host) {
    const Attrs all = PrinterAttrs(p, host);
    Attrs out;
    for (auto& g : rq.groups) {
        for (auto& a : g.attrs) {
            if (g.tag == ipp::OperationGroup && kOperationAttrs.count(a.name)) continue;
            if (std::find(kTemplate.begin(), kTemplate.end(), a.name) == kTemplate.end()) {
                out.push_back({a.name, {{ipp::Unsupported, "", {}}}});
                a.values.clear();
                continue;
            }
            Attr bad{a.name, {}};
            std::vector<ipp::Value> good;
            for (auto& v : a.values) {
                if (a.name == "media-col") {
                    if (v.tag != ipp::BegCollection) { bad.values.push_back(v); continue; }
                    Attrs b = SplitMediaCol(p, all, v.members);
                    if (!b.empty()) bad.values.push_back({ipp::BegCollection, "", b});
                    if (!v.members.empty()) good.push_back(v);
                } else if (a.name == "media") {
                    int w = 0, h = 0;
                    (ParseMedia(v.data, w, h) && SupportsMedia(p, w, h) ? good : bad.values).push_back(v);
                } else (SupportsValue(all, a.name, v) ? good : bad.values).push_back(v);
            }
            a.values = good;
            if (!bad.values.empty()) out.push_back(bad);
        }
    }
    return out;
}

/********************************************************************
 요청의 job-id나 job-uri에 해당하는 작업을 찾는다.
 @param rq IPP 요청
 @param p 작업이 속한 프린터. id가 비어 있으면 모든 프린터에서 찾는다
 @return 찾은 작업. 없으면 nullptr
********************************************************************/
JobPtr FindJob(const ipp::Request& rq, const Printer& p) {
    int id = rq.Int("job-id", 0);
    if (!id) { std::string u = rq.Str("job-uri"); id = atoi(u.c_str() + u.rfind('/') + 1); }
    std::lock_guard lk(g_mx);
    for (auto& j : g_jobs) if (j->id == id && (p.id.empty() || j->printerId == p.id)) return j;
    return nullptr;
}

/************************************************************************
 IPP 요청 하나를 처리한다. 인쇄 요청이면 문서를 받아 대기열에 넣는다.
 @param rq 해석한 요청. 처리하면서 지원하지 않는 속성이 빠진다
 @param body 요청 본문. 속성 다음의 문서 데이터 위치에 있어야 한다
 @param path HTTP 요청 경로
 @param host 응답 URI에 넣을 "이름:포트"
 @param from 보낸 기기. mac은 인쇄나 작업 요청일 때 이 함수가 찾아 넣는다
 @param localIp 연결을 받은 이 PC의 IP 주소
 @return HTTP 본문으로 보낼 IPP 응답. 오류도 IPP 상태 코드로 담는다
************************************************************************/
std::string HandleIpp(ipp::Request& rq, Body& body, const std::string& path, std::string host, Device& from, const std::string& localIp) {
    auto fail = [&](uint16_t c) { return ipp::Encode(rq, c, {}); };
    if (rq.major != 1 && rq.major != 2) return fail(0x0503);
    if (rq.groups.empty() || rq.groups[0].tag != ipp::OperationGroup) return fail(0x0400);
    // 첫째와 둘째 속성이어야 하고, 문자 집합은 utf-8만 지원 (RFC 8011 4.1.4절)
    const Attrs& first = rq.groups[0].attrs;
    if (first.size() < 2 || first[0].name != "attributes-charset" || first[1].name != "attributes-natural-language" ||
        first[0].values.empty() || first[1].values.empty()) return fail(0x0400);
    if (Lower(first[0].values[0].data) != "utf-8") return fail(0x040D);

    std::string target = path;
    size_t jp = target.find("/job/");
    if (jp != target.npos) target.resize(jp);
    Printer p;
    if (!FindPrinter(target, p)) return fail(0x0406);
    if (rq.op != 0x000B && rq.op != 0x0004 && from.mac.empty() && !from.self) from = FindDevice(from.ip, localIp, g_cfg.dir);
    // MAC을 알면 IP가 바뀌어도 같은 기기로 본다. 한쪽만 알면 다른 기기로 본다
    auto mine = [&](const JobPtr& j) { return j->from.mac.empty() && from.mac.empty() ? j->from.ip == from.ip : j->from.mac == from.mac; };
    const std::set<std::string> brief{"job-uri", "job-id", "job-state", "job-state-reasons", "job-state-message"};
    Attrs unsup;
    auto withUnsup = [&](uint16_t c, std::vector<ipp::Group> g) {
        if (!unsup.empty()) g.insert(g.begin(), {ipp::UnsupportedGroup, unsup});
        return ipp::Encode(rq, c ? c : unsup.empty() ? 0 : 0x0001, g);
    };
    auto jobReply = [&](const JobPtr& j) {
        Attrs a = JobAttrs(j, host, true);
        std::erase_if(a, [&](auto& x) { return !brief.count(x.name); });
        return withUnsup(0, {{ipp::JobGroup, a}});
    };
    auto badDoc = [&]() -> uint16_t {
        std::string f = Lower(rq.Str("document-format", "application/octet-stream"));
        if (std::find(kFormats.begin(), kFormats.end(), f) == kFormats.end()) return 0x040A;
        if (rq.Str("compression", "none") != "none") return 0x040F;
        return 0;
    };
    auto submit = [&](const JobPtr& j) {
        uint16_t rc = Receive(body, j);
        {
            std::lock_guard lk(g_mx);
            if (!rc && j->state != Pending) {       // 받는 동안 취소됨
                DeleteFileW(j->file.c_str());
                return fail(0x0404);
            }
            if (rc && j->state == Pending) { j->state = Aborted; j->open = false; j->ended = GetTickCount64(); if (j->ask) ++g_askSeq; }
            // 수신이 끝났음을 같은 잠금 안에서 표시한다. 이 뒤에 온 취소나 거부는 직접 문서를 지운다
            if (!rc) j->hasDoc = true;
            j->uploading = false; j->touched = GetTickCount64();
        }
        if (rc) {
            Log("작업 %d 수신 실패 (0x%04x)", j->id, rc);
            return fail(rc);
        }
        Log("작업 %d 접수: %s, %s, %lldKB, %d부, %s, 용지 %dx%d, %s", j->id, j->printerName.c_str(),
            rq.Str("document-format", "?").c_str(), j->bytes.load() / 1024, j->copies, j->sides.c_str(), j->w / 100, j->h / 100, from.ip.c_str());
        if (!j->open || rq.Int("last-document", 1)) CloseJob(j);
        return jobReply(j);
    };

    if (rq.op == 0x0002 || rq.op == 0x0004 || rq.op == 0x0005) {
        if (auto c = rq.op == 0x0005 ? (uint16_t)0 : badDoc()) return fail(c);
        bool fidelity = rq.Int("ipp-attribute-fidelity", 0) == 1;
        unsup = TakeUnsupported(rq, p, host);
        if (fidelity && !unsup.empty()) return withUnsup(0x040B, {});
    }

    switch (rq.op) {
    case 0x000B:    // Get-Printer-Attributes
        if (auto c = badDoc()) return fail(c);
        return ipp::Encode(rq, 0, {{ipp::PrinterGroup, Filter(rq, PrinterAttrs(p, host), {})}});
    case 0x0004:    // Validate-Job
        return withUnsup(0, {});
    case 0x0002: {  // Print-Job
        uint16_t why = 0; auto j = NewJob(p, rq, from, why);
        if (!j) return fail(why);
        WriteStatus();
        return submit(j);
    }
    case 0x0005: {  // Create-Job
        uint16_t why = 0; auto j = NewJob(p, rq, from, why);
        if (!j) return fail(why);
        WriteStatus();
        {
        std::lock_guard lk(g_mx);
        j->open = true; j->touched = GetTickCount64();
        }
        return jobReply(j);
    }
    case 0x0006: {  // Send-Document
        auto j = FindJob(rq, p);
        if (!j) return fail(0x0406);
        if (!mine(j)) return fail(0x0403);                          // client-error-not-authorized
        if (!rq.Find("last-document")) return fail(0x0400);         // 필수 속성 (RFC 8011 4.3.1.1절)
        bool data = body.HasData();     // 연결에서 읽으므로 잠금 밖에서 확인
        {
            std::lock_guard lk(g_mx);
            if (!j->open || j->state != Pending) return fail(0x0404);
            if (j->uploading) return fail(0x0507);              // busy: 다른 연결에서 문서를 받는 중
            if (data && j->hasDoc) return fail(0x0509);         // 문서는 작업당 하나
            j->touched = GetTickCount64();
            j->uploading = data;
        }
        if (!data) {
            if (body.bad || !rq.Int("last-document", 1)) return fail(0x0400);   // false면 데이터가 필수 (RFC 8011 4.3.1.1절)
            CloseJob(j);
            return jobReply(j);
        }
        uint16_t c = badDoc();
        std::string r = c ? fail(c) : submit(j);
        std::lock_guard lk(g_mx);
        j->uploading = false; j->touched = GetTickCount64();
        return r;
    }
    case 0x003B: {  // Close-Job
        auto j = FindJob(rq, p);
        if (!j) return fail(0x0406);
        if (!mine(j)) return fail(0x0403);
        {
            std::lock_guard lk(g_mx);
            if (!j->open || j->state != Pending) return fail(0x0404);
            if (j->uploading) return fail(0x0507);
        }
        CloseJob(j);
        return jobReply(j);
    }
    case 0x0008: {  // Cancel-Job
        auto j = FindJob(rq, p);
        if (!j) return fail(0x0406);
        if (!mine(j)) return fail(0x0403);              // 보낸 기기만 취소할 수 있다 (RFC 8011 4.3.3절)
        std::lock_guard lk(g_mx);
        if (j->state >= Canceled || j->cancel) return fail(0x0404);
        j->cancel = true;
        if (j->state == Pending) {
            j->open = false; j->state = Canceled; j->ended = GetTickCount64();
            if (!j->uploading) DeleteFileW(j->file.c_str());
            if (j->ask) { ++g_askSeq; g_dropped[j->from.mac] = {j->ask, GetTickCount64()}; }
        }
        return fail(0);
    }
    case 0x0009: {  // Get-Job-Attributes
        auto j = FindJob(rq, p);
        if (!j) return fail(0x0406);
        return ipp::Encode(rq, 0, {{ipp::JobGroup, Filter(rq, JobAttrs(j, host, mine(j)), {})}});
    }
    case 0x000A: {  // Get-Jobs
        std::string which = rq.Str("which-jobs", "not-completed");
        if (which != "completed" && which != "not-completed") {     // RFC 8011 4.2.6.1절
            unsup.push_back(*rq.Find("which-jobs"));
            return withUnsup(0x040B, {});
        }
        const bool done = which == "completed", my = rq.Int("my-jobs", 0) != 0;
        std::string user = rq.Str("requesting-user-name");
        int limit = rq.Int("limit", 100);
        std::vector<JobPtr> js; { std::lock_guard lk(g_mx); js = g_jobs; }
        if (done) std::reverse(js.begin(), js.end());
        std::vector<ipp::Group> gs;
        for (auto& j : js) {
            if (j->printerId != p.id || (j->state >= Canceled) != done || (my && (!mine(j) || j->user != user))) continue;
            if ((int)gs.size() >= limit) break;
            gs.push_back({ipp::JobGroup, Filter(rq, JobAttrs(j, host, mine(j)), {"job-uri", "job-id"})});
        }
        return ipp::Encode(rq, 0, gs);
    }
    }
    return fail(0x0501);
}

/***************************************
 HTML에 넣을 수 있게 특수 문자를 바꾼다.
 @param s 원본 문자열 (UTF-8)
 @return 바꾼 문자열
***************************************/
std::string Html(const std::string& s) {
    std::string r;
    for (char c : s) switch (c) {
        case '<': r += "&lt;"; break; case '>': r += "&gt;"; break;
        case '&': r += "&amp;"; break; case '"': r += "&quot;"; break; default: r += c;
    }
    return r;
}
/**************************************************************************************************************
 상태 페이지에 넣을 소스 코드 링크를 만든다.
 네트워크로 이용하는 사람에게 소스 코드를 받을 곳을 알린다 (AGPL 13절). 주소가 정해지기 전에는 표시하지 않는다.
 @return 링크 HTML. PRODUCT_SOURCE_URL이 비어 있으면 빈 문자열
**************************************************************************************************************/
std::string SourceLink() {
    const std::string u = PRODUCT_SOURCE_URL;
    return u.empty() ? "" : " · <a href=\"" + Html(u) + "\">소스 코드</a>";
}
/*********************************************************************************
 브라우저에 보여 줄 상태 페이지를 만든다. 작업 제목이나 사용자 이름은 넣지 않는다.
 @return HTML 문서 (UTF-8)
*********************************************************************************/
std::string StatusPage() {
    std::lock_guard lk(g_mx);
    const bool searching = g_printers.empty() && !g_searched;
    std::string h = "<!doctype html><html lang=ko><meta charset=utf-8><meta name=viewport content='width=device-width'>"
        "<meta http-equiv=refresh content=" + std::string(searching ? "2" : "10") + ">"
        "<title>" PRODUCT_NAME "</title><style>body{font:16px/1.6 'Malgun Gothic',system-ui;max-width:720px;margin:32px auto;"
        "padding:0 16px;color:#222}table{border-collapse:collapse;width:100%}td,th{text-align:left;padding:8px;"
        "border-bottom:1px solid #ddd}small{color:#666}</style><h1>" PRODUCT_NAME "</h1><p>버전 " APP_VERSION " · 실행 중</p>"
        "<h2>공유 중인 프린터</h2><table><tr><th>이름<th>컬러<th>양면<th>기본 용지";
    for (auto& p : g_printers)
        h += "<tr><td>" + Html(p.display) + (p.isDefault ? " <small>(기본)</small>" : "") + "<td>" + (p.color ? "예" : "아니요") +
             "<td>" + (p.duplex ? "예" : "아니요") + "<td>" + MediaName(p.defMedia);
    if (searching) h += "<tr><td colspan=4>프린터를 찾는 중입니다. 잠시 후 자동으로 표시됩니다.";
    else if (g_printers.empty()) h += "<tr><td colspan=4>공유할 프린터가 없습니다. 네트워크 프린터는 Windows에 로그인한 뒤 표시됩니다.";
    return h + "</table><p><small>AirPrint는 Apple Inc.의 상표입니다. 이 제품은 Apple과 관련이 없습니다.<br>"
        PRODUCT_COPYRIGHT " · 라이선스 " PRODUCT_LICENSE + SourceLink() + "</small></html>";
}

/***********************************************************************
 Host 헤더의 문법을 확인한다.
 Host = uri-host [ ":" port ] (RFC 9110 7.2절). 빈 값은 문법상 허용된다.
 @param h 헤더 값
 @return 문법에 맞으면 true
***********************************************************************/
bool ValidHost(const std::string& h) {
    size_t e = 0;
    if (!h.empty() && h[0] == '[') {
        e = h.find(']');
        if (e == h.npos || h.substr(1, e - 1).find_first_not_of("0123456789abcdefABCDEFvV:.%-_~") != h.npos) return false;
        ++e;
    } else {
        e = std::min(h.find(':'), h.size());
        for (size_t i = 0; i < e; ++i)
            if (!isalnum((unsigned char)h[i]) && !strchr("-._~%!$&'()*+,;=", h[i])) return false;
    }
    if (e == h.size()) return true;
    return h[e] == ':' && h.size() - e <= 6 && h.find_first_not_of("0123456789", e + 1) == h.npos;
}
/********************************************************************************************************************
 요청의 Host가 이 PC를 가리키는지 확인한다.
 이 PC를 가리키는 이름인지 확인한다. 웹 페이지가 자기 도메인을 이 PC의 IP로 바꿔(DNS rebinding) 접근하는 것을 막는다.
 @param host Host 값. ":포트"가 붙어 있어도 된다
 @param localIp 연결을 받은 이 PC의 IP 주소
 @return 이 PC의 IP, localhost, PC 이름 중 하나면 true
********************************************************************************************************************/
bool OurHost(const std::string& host, const std::string& localIp) {
    std::string h = Lower(host.substr(0, host.find(':')));      // IPv4로만 수신하므로 [IPv6]는 해당하지 않는다
    if (!h.empty() && h.back() == '.') h.pop_back();
    if (h == localIp || h == "localhost" || h == Lower(MdnsHost()) + ".local") return true;
    static std::mutex mx; static std::set<std::string> names; static ULONGLONG at = 0;
    std::lock_guard lk(mx);
    if (names.empty() || GetTickCount64() - at > 60000) {
        names.clear(); at = GetTickCount64();
        const std::string pc = Lower(HostName());
        names.insert({pc, pc + ".local"});
        for (auto f : {ComputerNameNetBIOS, ComputerNameDnsFullyQualified}) {
            wchar_t b[256]; DWORD n = 256;
            if (GetComputerNameExW(f, b, &n) && n) names.insert(Lower(ToUtf8(std::wstring(b, n))));
        }
        // 공유기나 회사 네트워크가 정한 접미사 (예: pc.lan)
        ULONG sz = 32768; std::vector<char> b(sz);
        const ULONG fl = GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
        ULONG rc = GetAdaptersAddresses(AF_INET, fl, nullptr, (IP_ADAPTER_ADDRESSES*)b.data(), &sz);
        if (rc == ERROR_BUFFER_OVERFLOW) { b.resize(sz); rc = GetAdaptersAddresses(AF_INET, fl, nullptr, (IP_ADAPTER_ADDRESSES*)b.data(), &sz); }
        if (!rc) for (auto* a = (IP_ADAPTER_ADDRESSES*)b.data(); a; a = a->Next)
            if (a->DnsSuffix && *a->DnsSuffix) names.insert(pc + "." + Lower(ToUtf8(a->DnsSuffix)));
    }
    return names.count(h) > 0;
}
/*******************************************************
 Content-Length 헤더 값을 읽는다.
 같은 값의 반복만 허용한다 (RFC 9112 6.3절). 잘못되면 -1
 @param v 헤더 값. 헤더가 여러 번 왔으면 쉼표로 이은 값
 @return 본문의 바이트 수
*******************************************************/
long long ContentLength(const std::string& v) {
    long long r = -1; std::stringstream ss(v); std::string x;
    while (std::getline(ss, x, ',')) {
        x = Trim(x);
        if (x.empty() || x.size() > 15 || x.find_first_not_of("0123456789") != x.npos) return -1;
        long long n = atoll(x.c_str());
        if (r >= 0 && r != n) return -1;
        r = n;
    }
    return !v.empty() && v.back() == ',' ? -1 : r;
}

/**********************************************************************************************************************
 연결 하나를 처리한다. 연결이 끝날 때까지 요청을 차례로 받아 응답하고 소켓을 닫는다. 연결마다 별도 스레드에서 호출한다.
 @param s 연결된 소켓
 @param peer 보낸 기기의 IP 주소
 @return 없음
**********************************************************************************************************************/
void Serve(SOCKET s, std::string peer) {
    Conn c{s, {}, 0};
    DWORD to = 60000; BOOL on = TRUE;
    char ip[32]{}; sockaddr_in me{}; int ml = sizeof me;
    getsockname(s, (sockaddr*)&me, &ml); inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
    const std::string localIp = ip;
    Device from{peer, {}, false};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char*)&to, sizeof to);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&on, sizeof on);
    while (!g_stop) {
        std::string line;
        c.Limit(kIdleMs);
        if (c.pos == c.buf.size() && !c.Fill()) break;
        c.Limit(kHeaderMs);
        if (!c.Line(line)) break;
        if (line.empty()) continue;
        std::stringstream ss(line); std::string method, path, ver;
        ss >> method >> path >> ver;
        std::map<std::string, std::string> h; bool ok = true, bad = false; int lines = 0;
        while ((ok = c.Line(line)) && !line.empty()) {
            if (++lines > 100) { ok = false; break; }
            size_t e = line.find(':');
            // 이름과 콜론 사이 공백, 줄 접기(obs-fold), 콜론 없는 줄은 거부 (RFC 9112 5.1, 5.2절)
            if (e == line.npos || !e || line.find_first_of(" \t") < e) { bad = true; continue; }
            std::string k = Lower(line.substr(0, e)), v = Trim(line.substr(e + 1));
            if (!h.count(k)) h[k] = v;
            else if (k == "host") bad = true;
            else h[k] += ", " + v;
        }
        if (!ok || ver.rfind("HTTP/1.", 0)) break;
        c.LimitBody();
        if (ver != "HTTP/1.0" && !h.count("host")) bad = true;
        if (const std::string lp = Lower(path); lp.rfind("http://", 0) == 0 || lp.rfind("ipp://", 0) == 0) {
            // absolute-form이면 Host 대신 그 안의 이름을 쓴다 (RFC 9112 3.2.2절)
            const size_t b = path.find("//") + 2, e = std::min(path.find_first_of("/?", b), path.size());
            if (h.count("host") && !ValidHost(h["host"])) bad = true;
            h["host"] = path.substr(b, e - b);
            if (h["host"].empty()) bad = true;
            path = e < path.size() && path[e] == '/' ? path.substr(e) : "/" + path.substr(e);
        }
        if (h.count("host") && !ValidHost(h["host"])) bad = true;
        const bool hasTe = h.count("transfer-encoding") > 0, hasCl = h.count("content-length") > 0;
        const std::string te = Lower(h["transfer-encoding"]);
        const bool chunked = hasTe && Trim(te.substr(te.rfind(',') + 1)) == "chunked";
        const long long len = hasCl ? ContentLength(h["content-length"]) : 0;
        if ((hasTe && !chunked) || (!hasTe && len < 0)) bad = true;
        bool keep = ver != "HTTP/1.0" && Lower(h["connection"]) != "close";
        if (size_t q = path.find('?'); q != path.npos) path.resize(q);
        // Host 값은 응답 URI에 들어가므로 안전한 문자만 허용
        std::string host = h["host"];
        if (host.empty() || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_:[]") != host.npos)
            host = MdnsHost() + ".local";
        if (host.find(':') == host.npos) host += ":" + std::to_string(g_cfg.port);

        if (hasTe && hasCl) keep = false;       // 요청 밀반입 방지 (RFC 9112 6.1절)

        auto reply = [&](int code, const char* msg, const char* type, const std::string& b, bool withBody = true, const char* extra = "") {
            char hd[512];
            snprintf(hd, sizeof hd, "HTTP/1.1 %d %s\r\nServer: " PRODUCT_ID "/" APP_VERSION " IPP/2.0\r\nContent-Type: %s\r\n"
                     "Content-Length: %zu\r\nCache-Control: no-cache\r\nX-Content-Type-Options: nosniff\r\n%sConnection: %s\r\n\r\n",
                     code, msg, type, b.size(), extra, keep ? "keep-alive" : "close");
            return c.Send(hd + (withBody ? b : ""));
        };
        if (!g_enabled) { keep = false; reply(503, "Service Unavailable", "text/plain", ""); break; }   // 꺼진 뒤 남아 있던 연결
        if (bad) { keep = false; reply(400, "Bad Request", "text/plain", ""); break; }
        if (!h["host"].empty() && !OurHost(h["host"], localIp)) {
            static std::mutex mx; static std::set<std::string> seen;    // 정상 기기가 막혔는지 확인할 수 있게 이름마다 한 번만 기록
            { std::lock_guard lk(mx); if (seen.size() < 20 && seen.insert(h["host"].substr(0, 100)).second) Log("이 PC의 이름이 아닌 Host 거부: %s (%s)", h["host"].substr(0, 100).c_str(), peer.c_str()); }
            keep = false; reply(421, "Misdirected Request", "text/plain", ""); break; }
        if (method == "GET" || method == "HEAD") {
            Body body{c, chunked, chunked ? 0 : len};      // 본문이 있으면 버려야 다음 요청으로 오인하지 않는다 (RFC 9112 9.3절)
            if (h.count("expect") || !body.Drain()) keep = false;
            if (body.bad) { reply(400, "Bad Request", "text/plain", ""); break; }
            bool root = path == "/" || path.rfind("/ipp/print", 0) == 0;
            if (!reply(root ? 200 : 404, root ? "OK" : "Not Found", "text/html; charset=utf-8", root ? StatusPage() : "Not Found", method == "GET")) break;
            if (!keep) break;
            continue;
        }
        if (method != "POST") { keep = false; reply(405, "Method Not Allowed", "text/plain", "", true, "Allow: GET, HEAD, POST\r\n"); break; }
        // application/ipp만 허용: 웹 페이지가 브라우저를 통해 몰래 인쇄를 보내는 것(CSRF)도 막는다
        if (Lower(h["content-type"]).rfind("application/ipp", 0)) { keep = false; reply(415, "Unsupported Media Type", "text/plain", ""); break; }
        if (chunked && te != "chunked") { keep = false; reply(501, "Not Implemented", "text/plain", ""); break; }   // gzip 등은 해독 불가
        if (!chunked && !hasCl) { keep = false; reply(411, "Length Required", "text/plain", ""); break; }
        if (Lower(h["expect"]) == "100-continue" && !c.Send("HTTP/1.1 100 Continue\r\n\r\n")) break;
        Body body{c, chunked, chunked ? 0 : len};
        ipp::Request rq;
        if (!ipp::Parse([&](void* p, size_t n) { return body.Exact(p, n); }, rq)) { keep = false; reply(400, "Bad Request", "text/plain", ""); break; }
        std::string out = HandleIpp(rq, body, path, host, from, localIp);
        if (!body.Drain()) keep = false;
        if (body.bad) { reply(400, "Bad Request", "text/plain", ""); break; }
        if (!reply(200, "OK", "application/ipp", out) || !keep) break;
    }
    // 읽지 않은 데이터가 남은 채 닫으면 RST로 응답이 유실될 수 있어 잠시 비운다 (RFC 9112 9.6절)
    shutdown(s, SD_SEND);
    to = 500; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof to);
    char junk[65536];
    for (int i = 0; i < 64 && recv(s, junk, sizeof junk, 0) > 0; ++i) {}
    closesocket(s);
}

/*********************************************************************************************************
 연결을 받는 스레드의 본체. 켜기/끄기에 따라 포트를 열고 닫으며, 연결 수가 한도를 넘으면 503으로 거절한다.
 @return 없음
*********************************************************************************************************/
void AcceptLoop() {
    while (!g_stop) {
        if (!g_enabled) {
            if (g_listen != INVALID_SOCKET) {
                closesocket(g_listen); g_listen = INVALID_SOCKET;
                Log("프린터 공유 끔: 포트 %d 닫음", g_cfg.port);
            }
            WriteStatus();
            HANDLE w[2] = {g_stopEvent, g_toggle};
            if (!g_enabled) WaitForMultipleObjects(2, w, FALSE, INFINITE);
            continue;
        }
        if (g_listen == INVALID_SOCKET) {       // 포트가 사용 중이면 빌 때까지 재시도
            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            BOOL on = TRUE; setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char*)&on, sizeof on);
            sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((u_short)g_cfg.port);
            if (!g_cfg.iface.empty()) inet_pton(AF_INET, g_cfg.iface.c_str(), &a.sin_addr);
            if (bind(s, (sockaddr*)&a, sizeof a) || listen(s, 32)) {
                int e = WSAGetLastError();
                Log("포트 %d 열기 실패 (%d). 10초 후 다시 시도합니다", g_cfg.port, e);
                closesocket(s);
                { std::lock_guard sl(g_statusMx); g_portError = "포트 " + std::to_string(g_cfg.port) + "을(를) 열 수 없습니다 (오류 " + std::to_string(e) + "). 다른 프로그램이 사용 중인지 확인하세요."; }
                WriteStatus();
                HANDLE w[2] = {g_stopEvent, g_toggle};
                WaitForMultipleObjects(2, w, FALSE, 10000);
                continue;
            }
            g_listen = s;
            Log("IPP 서버 시작: 포트 %d", g_cfg.port);
            { std::lock_guard sl(g_statusMx); g_portError.clear(); }
            WriteStatus();
        }
        fd_set fs; FD_ZERO(&fs); const SOCKET ls = g_listen; FD_SET(ls, &fs);
        timeval tv{0, 500000};
        if (select(0, &fs, nullptr, nullptr, &tv) <= 0) continue;
        sockaddr_in a{}; int al = sizeof a;
        SOCKET c = accept(g_listen, (sockaddr*)&a, &al);
        if (c == INVALID_SOCKET) continue;
        char ip[32]; inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
        {
            std::lock_guard lk(g_connMx);
            auto it = g_connsBy.find(ip);
            if (g_conns >= kMaxConns || (it != g_connsBy.end() && it->second >= kMaxConnsPerPeer)) {
                static const char full[] = "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 5\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                u_long nb = 1; ioctlsocket(c, FIONBIO, &nb);
                send(c, full, sizeof full - 1, 0);
                closesocket(c);
                continue;
            }
            ++g_conns; ++g_connsBy[ip];
        }
        std::thread([c, p = std::string(ip)] {
            try { Serve(c, p); } catch (const std::exception& e) { Log("연결 처리 오류: %s", e.what()); closesocket(c); }
            std::lock_guard lk(g_connMx);
            --g_conns;
            if (!--g_connsBy[p]) g_connsBy.erase(p);
        }).detach();
    }
    if (g_listen != INVALID_SOCKET) closesocket(g_listen);
}

/**************************************************************************************************
 프린터 목록을 관리하는 스레드의 본체. 60초마다, 그리고 ServerRefresh()가 호출되면 목록을 갱신한다.
 @return 없음
**************************************************************************************************/
void PrinterLoop() {
    HANDLE w[2] = {g_stopEvent, g_refresh};
    while (!g_stop) {
        LoadPrinters();
        g_searched = true;
        WriteStatus();
        {   // 다음 Send-Document가 제한 시간 안에 오지 않은 작업 마감
            std::vector<JobPtr> late;
            {
                std::lock_guard lk(g_mx);
                for (auto& j : g_jobs)
                    if (j->open && !j->uploading && GetTickCount64() - j->touched > 120000) late.push_back(j);
            }
            for (auto& j : late) CloseJob(j);       // multiple-operation-time-out-action = process-job
        }
        if (WaitForMultipleObjects(2, w, FALSE, 60000) == WAIT_OBJECT_0 + 1) WaitForSingleObject(g_stopEvent, 3000);
    }
}

/********************************************************************************
 보류 중인 작업을 인쇄하거나 끝낸다.
 @param pick 대상인지 확인하는 함수. g_mx를 잡은 채 호출한다
 @param print true면 보류를 풀어 인쇄하고, false면 aborted로 끝내고 문서를 지운다
 @param why 끝낼 때 휴대폰에 알릴 이유 (영어)
 @return 처리한 작업 수
********************************************************************************/
int ReleaseHeld(const std::function<bool(const Job&)>& pick, bool print, const char* why) {
    std::vector<JobPtr> go; int n = 0;
    {
        std::lock_guard lk(g_mx);
        for (auto& j : g_jobs) {
            if (!j->ask || j->state != Pending || !pick(*j)) continue;
            ++n; ++g_askSeq;
            if (print) {
                j->ask = 0;
                // 아직 받는 중이면 다 받은 뒤 CloseJob()이 넣는다
                if (!j->open && j->hasDoc && !j->queued) { j->queued = true; go.push_back(j); }
            } else {
                j->open = false; j->state = Aborted; j->error = why; j->ended = GetTickCount64();
                g_dropped.erase(j->from.mac);
                if (!j->uploading) DeleteFileW(j->file.c_str());       // 받는 중이면 Receive()가 지운다
            }
        }
    }
    for (auto& j : go) Enqueue(j);
    if (n) WriteStatus();
    return n;
}
/***************************************************************************************************
 허용을 기다리는 시간이 지난 작업을 끝내는 스레드의 본체. 사용자가 거부한 것과 같이 기억하지 않는다.
 @return 없음
***************************************************************************************************/
void HeldLoop() {
    while (WaitForSingleObject(g_stopEvent, 1000) == WAIT_TIMEOUT) {
        const ULONGLONG now = GetTickCount64(), limit = HoldMs(g_cfg.dir);
        if (const int n = ReleaseHeld([&](const Job& j) { return now - j.heldAt >= limit; }, false, "Not approved in time"))
            Log("허용하지 않은 채 시간이 지나 작업 %d개를 끝냈습니다", n);
        if (static ULONGLONG saved = now; now - saved >= 60000) { saved = now; SaveTouched(g_cfg.dir + L"\\devices.ini"); }
        static int seen = -1;       // 취소 등으로 바뀐 것도 트레이에 알린다
        if (const int s = g_askSeq; s != seen) { seen = s; WriteStatus(); }
    }
}
/*************************************************************************************************************************
 기기를 허용에서 거부로 바꿨을 때, 아직 인쇄를 시작하지 않은 그 기기의 작업을 보류로 돌린다. 인쇄 중인 작업은 그대로 둔다.
 @param mac 기기의 MAC
 @return 없음
*************************************************************************************************************************/
void HoldJobs(const std::string& mac) {
    {
        std::lock_guard lk(g_mx);
        int ask = 0; std::vector<JobPtr> js;
        for (auto& j : g_jobs) if (j->state == Pending && j->from.mac == mac) { if (j->ask) ask = j->ask; else js.push_back(j); }
        if (js.empty()) return;
        if (!ask) ask = g_nextAsk++;
        for (auto& j : js) {
            j->ask = ask; j->heldAt = GetTickCount64(); j->queued = false;
            if (auto q = g_queues.find(j->printerId); q != g_queues.end()) std::erase(q->second, j);
        }
        ++g_askSeq;
    }
    WriteStatus();
}
/**************************************************************************************************************************************************
 트레이의 기기 요청 하나를 처리한다. 다른 프로그램이 보낼 수도 있으므로 모든 값을 검사한다.
 대기 중인 기기: "ALLOW\nask=번호\nmac=..\nname=..", "DENY\nask=번호\nmac=.."
 목록의 기기: "CHANGE\nmac=..\nstate=지금 상태\nto=바꿀 상태", "RENAME\nmac=..\nstate=..\nname=..", "FORGET\nmac=..\nstate=.." (상태는 allow, deny)
 그 밖: "DEVICES", "ASK\non=0|1"
 화면에 보인 번호나 상태를 함께 받아, 그 사이 바뀌었으면 적용하지 않고 오류로 답한다.
 @param op 요청 이름
 @param ss 요청의 나머지 줄
 @return DEVICES면 목록, 나머지는 "OK". 실패하면 "ERR 이유"
**************************************************************************************************************************************************/
std::string DeviceRequest(const std::string& op, std::stringstream& ss) {
    std::map<std::string, std::string> v;
    for (std::string l; std::getline(ss, l);) {
        const size_t e = l.find('=');
        if (e == l.npos || !v.emplace(l.substr(0, e), l.substr(e + 1)).second) return "ERR bad line";
    }
    static const std::map<std::string, std::set<std::string>> keys{{"DEVICES", {}}, {"ASK", {"on"}}, {"ALLOW", {"ask", "mac", "name"}}, {"DENY", {"ask", "mac"}},
        {"CHANGE", {"mac", "state", "to"}}, {"RENAME", {"mac", "state", "name"}}, {"FORGET", {"mac", "state"}}};
    std::set<std::string> have; for (auto& x : v) have.insert(x.first);
    if (have != keys.at(op)) return "ERR bad line";
    const std::wstring file = g_cfg.dir + L"\\devices.ini"; const std::string mac = v["mac"];
    if (op == "DEVICES") {
        const DeviceList list = Devices();
        std::string r = std::string("OK\nask=") + (list.ask ? "1" : "0") + "\n";
        std::map<int, std::vector<JobPtr>> asks;
        std::lock_guard lk(g_mx);
        for (auto& j : g_jobs) if (j->ask && j->state == Pending) asks[j->ask].push_back(j);
        for (auto& [id, js] : asks) {
            const Job& j = *js.back(); std::string printers; std::set<std::string> seen;
            for (auto& x : js) if (seen.insert(x->printerId).second) for (auto& p : g_printers) if (p.id == x->printerId) printers += (printers.empty() ? "" : ", ") + p.display;
            auto k = list.known.find(j.from.mac); const bool known = k != list.known.end();
            r += "wait=" + std::to_string(id) + "\nmac=" + j.from.mac + "\nip=" + j.from.ip + "\nclaimed=" + (j.user == "anonymous" ? "" : CleanName(j.user)) + "\nname=" + (known ? k->second.name : "") +
                 "\ndenied=" + (known ? "1" : "0") + "\nprinter=" + printers + "\njobs=" + std::to_string(js.size()) + "\n";
        }
        for (auto& [m, k] : list.known)
            r += "device=" + m + "\nmac=" + m + "\nstate=" + (k.allow ? "allow" : "deny") + "\nname=" + k.name + "\nip=" + k.ip + "\ntime=" + std::to_string(k.time) + "\n";
        return r;
    }
    auto done = [](const std::string& e) { return e.empty() ? std::string("OK") : "ERR " + e; };
    if (op == "ASK") {
        const bool on = v["on"] == "1";
        if (!on && v["on"] != "0") return "ERR bad value";
        const std::string e = ChangeDevices(file, [&](DeviceList& l) { l.ask = on; return std::string(); });
        if (e.empty()) Log("새 기기 확인 %s", on ? "켬" : "끔");
        if (e.empty() && !on) ReleaseHeld([](const Job&) { return true; }, true, "");
        return done(e);
    }
    if (!ValidMac(mac)) return "ERR bad mac";
    if (op == "ALLOW" || op == "DENY") {
        const bool allow = op == "ALLOW"; const int ask = atoi(v["ask"].c_str()); Device from; std::string claimed;
        auto pick = [&](const Job& j) { return j.ask == ask && j.from.mac == mac; };
        {
            std::lock_guard lk(g_mx);
            for (auto& j : g_jobs) if (ask > 0 && j->state == Pending && pick(*j)) { from = j->from; claimed = j->user == "anonymous" ? "" : j->user; }
        }
        if (from.mac.empty()) return "ERR not waiting";
        std::string name = v["name"];      // 이름을 정하지 않았으면 처음에는 기기가 알린 이름을 쓴다
        const std::string e = ChangeDevices(file, [&](DeviceList& l) { if (name.empty() && !l.known.count(mac)) name = claimed; return AddDevice(l, from, allow, name) ? std::string() : std::string("too many devices"); });
        if (allow && !e.empty()) return done(e);        // 거부는 기억하지 못해도 작업은 끝낸다
        // 저장하는 동안 새 번호로 보류된 작업도 인쇄하도록, 허용은 MAC만 본다. 거부는 화면에 보인 항목에만 적용한다
        const int n = ReleaseHeld([&](const Job& j) { return allow ? j.from.mac == mac : pick(j); }, allow, "Not approved on the PC");
        Log("기기 %s: %s, 작업 %d개", allow ? "허용" : "거부", MaskMac(mac).c_str(), n);
        return "OK";
    }
    const std::string to = v["to"];
    if (op == "CHANGE" && to != "allow" && to != "deny") return "ERR bad value";
    const std::string e = ChangeDevices(file, [&](DeviceList& l) -> std::string {
        auto it = l.known.find(mac);
        if (it == l.known.end() || v["state"] != (it->second.allow ? "allow" : "deny")) return "changed meanwhile";
        if (op == "FORGET") l.known.erase(it);
        else if (op == "RENAME") it->second.name = CleanName(v["name"]);
        else it->second.allow = to == "allow";
        return {};
    });
    if (!e.empty()) return done(e);
    if (op != "RENAME") Log("기기 목록에서 %s: %s", op == "FORGET" ? "삭제" : to == "allow" ? "허용으로 변경" : "거부로 변경", MaskMac(mac).c_str());
    if (op == "CHANGE" && to == "allow") ReleaseHeld([&](const Job& j) { return j.from.mac == mac; }, true, "");
    if (op == "CHANGE" && to == "deny" && Devices().ask) HoldJobs(mac);
    return "OK";
}

/************************************************************************************************************
 트레이의 프린터 설정 요청 하나를 처리한다. 다른 프로그램이 보낼 수도 있으므로 모든 값을 검사한다.
 요청: "LIST", "SET\n이름=값...", "RESET\nid=..." (id는 Printer::id). 기기에 관한 요청은 DeviceRequest() 참고
 @param rq 요청 (UTF-8)
 @return LIST면 프린터별 기능과 설정, SET과 RESET이면 "OK". 실패하면 "ERR 이유"
************************************************************************************************************/
std::string SettingsRequest(const std::string& rq) {
    std::stringstream ss(rq); std::string op, l, id; std::getline(ss, op);
    if (op == "DEVICES" || op == "ALLOW" || op == "DENY" || op == "CHANGE" || op == "RENAME" || op == "FORGET" || op == "ASK") return DeviceRequest(op, ss);
    std::lock_guard lk(g_pubMx);
    if (op == "LIST") {
        std::vector<Printer> now; { std::lock_guard g(g_mx); now = g_printers; }
        std::string r = "OK\n";
        for (size_t i = 0; i < g_found.size() && i < now.size(); ++i) {
            const Printer& p = g_found[i];
            auto list = [](const std::vector<std::string>& v) { std::string s; for (auto& x : v) s += (s.empty() ? "" : " ") + x; return s; };
            std::vector<std::string> names; for (auto& m : p.media) names.push_back(MediaName(m));
            r += "id=" + p.id + "\ndisplay=" + p.display + "\ncancolor=" + (p.color ? "1" : "0") + "\ncanduplex=" + (p.duplex ? "1" : "0") +
                 "\nallsizes=" + list(names) + "\ndrivertypes=" + list(p.driverTypes) + "\ncustom=" + (now[i].set.custom ? "1" : "0") + "\n" + now[i].set.Text();
        }
        return r;
    }
    if (op != "SET" && op != "RESET") return "ERR unknown request";
    PrinterSettings s; s.custom = true;
    while (std::getline(ss, l)) {
        const size_t e = l.find('=');
        if (e == l.npos) return "ERR bad line";
        if (l.compare(0, e, "id") == 0) id = l.substr(e + 1);
        else if (op == "RESET" || !s.Set(l.substr(0, e), l.substr(e + 1))) return "ERR bad value: " + l.substr(0, std::min<size_t>(e, 20));
    }
    auto it = std::find_if(g_found.begin(), g_found.end(), [&](auto& p) { return p.id == id; });
    if (it == g_found.end()) return "ERR unknown printer";
    auto all = g_settings;
    if (op == "RESET") all.erase(it->name);
    else {
        std::vector<std::string> names; for (auto& m : it->media) names.push_back(MediaName(m));
        PrinterSettings fit = s; fit.Fit(names, MediaName(it->defMedia));
        if (!(fit == s)) return "ERR unsupported or inconsistent value";
        if (!it->driverTypes.empty())
            for (auto& t : s.types) if (std::find(it->driverTypes.begin(), it->driverTypes.end(), t) == it->driverTypes.end()) return "ERR unsupported media type";
        all[it->name] = s;
    }
    if (!SavePrinterSettings(g_cfg.dir + L"\\printers.ini", all)) { Log("프린터 설정 저장 실패 (%lu)", GetLastError()); return "ERR cannot save"; }
    g_settings = std::move(all);
    Log("프린터 설정 %s: %s", op == "SET" ? "변경" : "초기화", it->name.c_str());
    Publish();
    return "OK";
}

/**************************************************************************************************
 트레이의 설정 요청을 명명된 파이프로 받는 스레드의 본체. 이 PC에 로그인한 사용자만 접속할 수 있다.
 요청 하나를 읽고 답한 뒤 끊는다. 응답하지 않는 상대는 2초 뒤에 끊어 다른 요청을 막지 않게 한다.
 @return 없음
**************************************************************************************************/
void PipeLoop() {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    wchar_t sddl[80]; swprintf_s(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x%lx;;;IU)", kPipeAccess);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr)) { Log("설정 통로 권한 준비 실패 (%lu)", GetLastError()); return; }
    const std::wstring name = kPipePrefix + std::to_wstring(GetCurrentProcessId());
    HANDLE p = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, &sa);
    const DWORD err = GetLastError();
    LocalFree(sa.lpSecurityDescriptor);
    if (p == INVALID_HANDLE_VALUE) { Log("설정 통로를 열지 못했습니다 (%lu)", err); return; }
    OVERLAPPED o{}; o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // 시작한 입출력이 끝나기를 기다린다. 시간이 지나거나 서비스가 끝나면 취소한다
    auto done = [&](BOOL started, DWORD ms, DWORD& n) {
        if (!started && GetLastError() != ERROR_IO_PENDING) return GetLastError() == ERROR_PIPE_CONNECTED;
        HANDLE w[2] = {g_stopEvent, o.hEvent};
        if (WaitForMultipleObjects(2, w, FALSE, ms) != WAIT_OBJECT_0 + 1) CancelIoEx(p, &o);
        return GetOverlappedResult(p, &o, &n, TRUE) != 0;
    };
    std::vector<char> b(65536);
    while (!g_stop) {
        DWORD n = 0;
        ResetEvent(o.hEvent);
        if (done(ConnectNamedPipe(p, &o), INFINITE, n)) {
            ResetEvent(o.hEvent);
            if (done(ReadFile(p, b.data(), (DWORD)b.size(), nullptr, &o), 2000, n)) {
                const std::string r = SettingsRequest(std::string(b.data(), n));
                ResetEvent(o.hEvent);
                if (done(WriteFile(p, r.data(), (DWORD)r.size(), nullptr, &o), 2000, n)) {
                    ResetEvent(o.hEvent);       // 상대가 답을 읽고 닫을 때까지 기다린다. 먼저 끊으면 답이 사라진다
                    done(ReadFile(p, b.data(), 1, nullptr, &o), 2000, n);
                }
            }
        } else if (!g_stop) Sleep(100);
        DisconnectNamedPipe(p);
    }
    CloseHandle(o.hEvent); CloseHandle(p);
}
}  // namespace

/**********************************************************************************************************
 프린터가 지원하는 가장 큰 용지로 TXT 레코드의 PaperMax 값을 정한다.
 값의 목록은 PWG 5100.14 표 3, 용지 크기는 값 이름이 가리키는 표준 용지(PWG 5101.1)에서 정했다. 단위 0.01mm
 @param media 지원하는 용지의 너비와 높이 목록 (0.01mm)
 @return "<legal-A4", "legal-A4", "isoC-A2", ">isoC-A2" 중 하나
**********************************************************************************************************/
const char* PaperMax(const std::vector<std::pair<int, int>>& media) {
    int best = 0;
    for (auto& m : media) {
        const int w = std::min(m.first, m.second), h = std::max(m.first, m.second);
        auto fits = [&](int a, int b) { return w >= a - 100 && h >= b - 100; };
        best = std::max(best, w > 42100 && h > 59500 ? 3 : fits(42000, 59400) ? 2 : fits(21000, 29700) || fits(21590, 27940) ? 1 : 0);
    }
    static const char* const v[] = {"<legal-A4", "legal-A4", "isoC-A2", ">isoC-A2"};
    return v[best];
}

/*********************************************************************************************************************
 서버와 mDNS 스레드를 시작하고 바로 돌아온다. g_stopEvent를 만든 뒤 한 번만 호출하고, 끝낼 때 ServerStop()을 호출한다.
 @param cfg 설정. dir은 쓸 수 있는 폴더여야 한다
 @return 시작했으면 true. Winsock을 초기화하지 못하면 false. 포트를 열지 못한 경우는 계속 재시도하므로 true
*********************************************************************************************************************/
bool ServerStart(const Config& cfg) {
    g_cfg = cfg;
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd)) return false;
    std::wstring sp = cfg.dir + L"\\spool";
    CreateDirectoryW(sp.c_str(), nullptr);
    WIN32_FIND_DATAW fd;            // 비정상 종료로 남은 스풀 파일 삭제
    HANDLE f = FindFirstFileW((sp + L"\\*.dat").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do DeleteFileW((sp + L"\\" + fd.cFileName).c_str()); while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    g_refresh = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_toggle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_enabled = GetFileAttributesW((cfg.dir + L"\\disabled").c_str()) == INVALID_FILE_ATTRIBUTES;
    MdnsEnable(g_enabled);
    if (!g_enabled) Log("프린터 공유가 꺼진 상태로 시작합니다");
    MdnsStart(cfg.iface, cfg.dir + L"\\mdns_names.txt");
    LoadDevices(cfg.dir + L"\\devices.ini");
    g_settings = LoadPrinterSettings(cfg.dir + L"\\printers.ini");
    std::lock_guard lk(g_mx);
    g_threads.emplace_back(AcceptLoop);
    g_threads.emplace_back(PipeLoop);
    g_threads.emplace_back(HeldLoop);
    g_threads.emplace_back(PrinterLoop);
    return true;
}
/*******************************************************************************************************
 프린터 공유를 켜거나 끄고 그 상태를 저장한다. 결과를 기다리지 않으며 실제 상태는 status.txt에 나타난다.
 @param on true면 켜고 false면 끈다. 이미 그 상태면 아무것도 하지 않는다
 @return 없음
*******************************************************************************************************/
void ServerEnable(bool on) {
    static std::mutex mx;
    std::lock_guard one(mx);
    if (g_enabled == on || !g_toggle) return;
    const std::wstring f = g_cfg.dir + L"\\disabled";
    bool saved;
    if (on) saved = DeleteFileW(f.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
    else {
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        saved = h != INVALID_HANDLE_VALUE;
        if (saved) CloseHandle(h);
    }
    { std::lock_guard sl(g_statusMx); g_saveError = saved ? "" : "켜기/끄기 상태를 저장하지 못해 PC를 다시 시작하면 유지되지 않습니다."; }
    Log("프린터 공유 %s 요청", on ? "켜기" : "끄기");
    g_enabled = on;
    MdnsEnable(on);
    SetEvent(g_toggle);
}
/************************************************************************************
 프린터 목록을 곧 다시 조회하게 한다. 사용자가 로그인하거나 로그오프했을 때 호출한다.
 @return 없음
************************************************************************************/
void ServerRefresh() { if (g_refresh) SetEvent(g_refresh); }
/*****************************************************************************************************
 모든 스레드를 끝내고 기다린다. 인쇄 중인 작업은 중단된다. ServerStart()가 성공한 뒤 한 번만 호출한다.
 @return 없음
*****************************************************************************************************/
void ServerStop() {
    std::vector<std::thread> t;
    { std::lock_guard lk(g_mx); g_stop = true; t.swap(g_threads); }
    SetEvent(g_stopEvent);
    g_cv.notify_all();
    for (auto& x : t) x.join();
    SaveTouched(g_cfg.dir + L"\\devices.ini");
    MdnsStop();
    DeleteFileW((g_cfg.dir + L"\\status.txt").c_str());
}
