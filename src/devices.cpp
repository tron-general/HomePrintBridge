// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***************************************************************************************
 파일: src/devices.cpp
 기능: 인쇄를 허용하거나 거부한 기기의 목록을 저장하고, 접속한 기기의 MAC 주소를 찾는다.
       MAC은 개인 정보이므로 목록 파일은 SYSTEM과 관리자만 읽을 수 있다.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
***************************************************************************************/
#include "devices.h"

#include "common.h"
#include "datadir.h"

#include <iphlpapi.h>
#include <netioapi.h>
#include <sddl.h>

#include <algorithm>
#include <ctime>
#include <sstream>

namespace {
constexpr size_t kMaxKnown = 200;
std::mutex g_changeMx;      // 목록을 바꾸고 저장하는 동안 잡는다. g_devMx보다 먼저 잡는다
std::mutex g_devMx;         // g_list와 g_touched를 보호. 이 잠금을 잡은 채 다른 잠금을 잡지 않는다
DeviceList g_list;
std::map<std::string, Device> g_touched;                // 아직 저장하지 않은 마지막 요청
std::map<std::string, long long> g_touchedAt;

/****************************************************************************
 저장하지 않은 마지막 요청까지 반영한 목록을 구한다. g_devMx를 잡고 호출한다.
 @return 목록의 복사본
****************************************************************************/
DeviceList Merged() {
    DeviceList r = g_list;
    for (auto& [mac, d] : g_touched) if (auto it = r.known.find(mac); it != r.known.end()) { it->second.ip = d.ip; it->second.time = g_touchedAt[mac]; }
    return r;
}

/******************************************************************
 MAC 주소를 AA:BB:CC:DD:EE:FF 형식으로 쓴다.
 @param b 6바이트
 @return 문자열. 모두 0이거나 여러 기기를 가리키는 주소면 빈 문자열
******************************************************************/
std::string MacText(const BYTE* b) {
    if ((b[0] & 1) || std::all_of(b, b + 6, [](BYTE x) { return !x; })) return {};
    char s[18]; snprintf(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
    return s;
}
/*************************************************************************************
 기기 목록을 파일에 쓴다. 임시 파일에 쓴 뒤 바꾸므로 도중에 꺼져도 원래 파일이 남는다.
 @param file devices.ini 경로
 @param list 쓸 목록
 @return 썼으면 true
*************************************************************************************/
bool Write(const std::wstring& file, const DeviceList& list) {
    std::string s = list.ask ? "ask=1\n" : "ask=0\n";
    for (auto& [mac, k] : list.known) s += std::string(k.allow ? "allow " : "deny ") + mac + " " + k.ip + " " + std::to_string(k.time) + " " + k.name + "\n";
    s += "end\n";
    // SYSTEM과 관리자만 접근한다. 폴더의 읽기 권한(일반 사용자)은 물려받지 않는다.
    // 서비스가 만든 파일에 다른 계정을 넣으면 다음에 시작할 때 PrepareDataDir()이 믿을 수 없는 파일로 보고 격리한다.
    // 콘솔 모드(테스트)는 일반 사용자로 실행되므로 소유자(OW)도 읽을 수 있어야 한다
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    const std::wstring sddl = L"D:P(A;;FA;;;SY)(A;;FA;;;" + OwnerSid() + (g_isService ? L")" : L")(A;;FA;;;OW)");
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr)) return false;
    const std::wstring t = file + L".tmp"; DeleteFileW(t.c_str());
    HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, 0, nullptr);
    const DWORD err = GetLastError(); LocalFree(sa.lpSecurityDescriptor); SetLastError(err);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0; const bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr) && n == s.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok && MoveFileExW(t.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}
#ifdef _DEBUG
/***********************************************************************************
 테스트용 파일(데이터 폴더의 testdevices.txt)에서 값을 찾는다. 디버그 빌드에만 있다.
 @param dir 데이터 폴더
 @param key 찾을 이름 (IP 주소 또는 hold)
 @param value 값을 받는다
 @return 파일이 있으면 true. 이름이 없으면 value는 비어 있다
***********************************************************************************/
bool TestValue(const std::wstring& dir, const std::string& key, std::string& value) {
    HANDLE h = CreateFileW((dir + L"\\testdevices.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char b[4096]; DWORD n = 0; ReadFile(h, b, sizeof b, &n, nullptr); CloseHandle(h);
    std::stringstream ss(std::string(b, n));
    for (std::string l; std::getline(ss, l);) if (l.rfind(key + "=", 0) == 0) value = Trim(l.substr(key.size() + 1));
    return true;
}
#endif
}  // namespace

/****************************************************************************************************************************
 접속한 기기의 MAC 주소를 찾는다. 이웃 테이블에 없으면 네트워크에 물어보므로 몇 초 걸릴 수 있다. 잠금을 잡고 호출하지 않는다.
 @param ip 상대의 IPv4 주소
 @param localIp 연결을 받은 이 PC의 IPv4 주소. 어느 네트워크 어댑터에서 찾을지 정한다
 @param dir 데이터 폴더. 디버그 빌드의 테스트에만 쓴다
 @return 찾은 기기. 찾지 못하면 mac이 비어 있다
****************************************************************************************************************************/
Device FindDevice(const std::string& ip, const std::string& localIp, [[maybe_unused]] const std::wstring& dir) {
    Device d{ip, {}, false};
#ifdef _DEBUG
    if (TestValue(dir, ip, d.mac)) return d;
#endif
    SOCKADDR_INET a{}, me{}; a.si_family = me.si_family = AF_INET;
    if (inet_pton(AF_INET, ip.c_str(), &a.Ipv4.sin_addr) != 1 || inet_pton(AF_INET, localIp.c_str(), &me.Ipv4.sin_addr) != 1) return d;
    if (a.Ipv4.sin_addr.s_net == 127) { d.self = true; return d; }
    PMIB_UNICASTIPADDRESS_TABLE t = nullptr; NET_LUID luid{}; bool found = false;
    if (GetUnicastIpAddressTable(AF_INET, &t)) return d;
    for (ULONG i = 0; i < t->NumEntries; ++i) {
        const ULONG x = t->Table[i].Address.Ipv4.sin_addr.s_addr;
        if (x == a.Ipv4.sin_addr.s_addr) d.self = true;
        if (x == me.Ipv4.sin_addr.s_addr) { luid = t->Table[i].InterfaceLuid; found = true; }
    }
    FreeMibTable(t);
    if (d.self || !found) return d;
    MIB_IPNET_ROW2 r{}; r.Address = a; r.InterfaceLuid = luid;
    const bool cached = !GetIpNetEntry2(&r) && r.PhysicalAddressLength == 6 && r.State != NlnsUnreachable && r.State != NlnsIncomplete;
    if (!cached) {
        r = {}; r.Address = a; r.InterfaceLuid = luid;
        if (ResolveIpNetEntry2(&r, &me) || r.PhysicalAddressLength != 6) return d;
    }
    d.mac = MacText(r.PhysicalAddress);
    return d;
}

/***************************************************************************************************************************
 기기나 사람이 정한 이름을 화면에 보여도 되게 정리한다. 제어 문자, 줄바꿈, 글자 방향을 바꾸는 문자, 보이지 않는 문자를 뺀다.
 @param name 원본 이름 (UTF-8)
 @return 최대 40글자의 이름. 남는 글자가 없으면 빈 문자열
***************************************************************************************************************************/
std::string CleanName(const std::string& name) {
    std::wstring r;
    for (wchar_t c : ToWide(name.substr(0, 1000))) {
        if (c < 32 || (c >= 0x7F && c < 0xA0) || c == 0xAD || c == 0x61C || c == 0x180E || (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) ||
            (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF || (c >= 0xFFF9 && c <= 0xFFFD)) continue;
        r += c;
    }
    if (r.size() > 40) r.resize(IS_HIGH_SURROGATE(r[39]) ? 39 : 40);
    return Trim(ToUtf8(r));
}
/***************************************************
 로그에 남길 수 있게 MAC 주소의 뒤 3바이트를 가린다.
 @param mac MAC 주소
 @return 예: AA:BB:CC:**:**:**
***************************************************/
std::string MaskMac(const std::string& mac) { return mac.substr(0, 8) + ":**:**:**"; }
/***********************************************
 저장하는 형식의 MAC 주소인지 확인한다.
 @param mac 확인할 문자열
 @return AA:BB:CC:DD:EE:FF 형식(대문자)이면 true
***********************************************/
bool ValidMac(const std::string& mac) {
    if (mac.size() != 17) return false;
    for (size_t i = 0; i < 17; ++i) if (i % 3 == 2 ? mac[i] != ':' : !strchr("0123456789ABCDEF", mac[i])) return false;
    return true;
}

/*********************************************************************************************
 저장된 기기 목록을 읽는다. 파일이 없거나 형식이 하나라도 다르면 아는 기기가 없는 것으로 한다.
 @param file devices.ini 경로
 @return 없음. 결과는 Devices()로 읽는다
*********************************************************************************************/
void LoadDevices(const std::wstring& file) {
    DeviceList list; std::string s; bool ok = false;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) ok = true;
    } else {
        char b[65536]; DWORD n;
        while (s.size() < (1 << 20) && ReadFile(h, b, sizeof b, &n, nullptr) && n) s.append(b, n);
        CloseHandle(h);
        // 첫 줄은 ask=, 가운데는 기기, 마지막 줄은 end. 중간에 잘린 파일도 알아볼 수 있다
        std::stringstream ss(s); std::string l; bool first = true, bad = false;
        while (!ok && !bad && std::getline(ss, l)) {
            if (first) { first = false; if (l == "ask=1" || l == "ask=0") list.ask = l == "ask=1"; else bad = true; }
            else if (l == "end") ok = true;
            else {      // allow|deny MAC IP 시각 이름
                std::stringstream f(l); std::string st, mac; KnownDevice k; in_addr a;
                f >> st >> mac >> k.ip >> k.time;
                if (!f || (st != "allow" && st != "deny") || !ValidMac(mac) || inet_pton(AF_INET, k.ip.c_str(), &a) != 1 || k.time < 0 || list.known.size() >= kMaxKnown) { bad = true; continue; }
                k.allow = st == "allow"; std::getline(f, k.name); k.name = CleanName(k.name);
                bad = !list.known.emplace(mac, k).second;
            }
        }
        ok = ok && !bad && !std::getline(ss, l);
    }
    if (!ok) { list = {}; Log("기기 목록을 읽을 수 없어 모든 기기를 허용하지 않은 상태로 시작합니다"); }
    std::lock_guard lk(g_devMx);
    g_list = std::move(list);
}
/************************
 현재 기기 목록을 구한다.
 @return 목록의 복사본
************************/
DeviceList Devices() { std::lock_guard lk(g_devMx); return Merged(); }
/***********************************************************
 이 기기의 인쇄 요청을 묻지 않고 인쇄해도 되는지 확인한다.
 @param d 접속한 기기
 @return 허용한 기기, 이 PC 자신, 확인 기능을 끈 경우면 true
***********************************************************/
bool DeviceAllowed(const Device& d) {
    std::lock_guard lk(g_devMx);
    if (!g_list.ask || d.self) return true;
    auto it = g_list.known.find(d.mac);
    return !d.mac.empty() && it != g_list.known.end() && it->second.allow;
}
/********************************************************************************************************************************
 목록에 기기를 넣거나 상태를 바꾼다. 200대가 넘으면 거부한 기기 중 가장 오래된 것부터 지운다. 허용한 기기는 저절로 지우지 않는다.
 @param list 바꿀 목록
 @param d 기기. mac이 있어야 한다
 @param allow true면 허용, false면 거부
 @param name 이름. 비어 있으면 있던 이름을 그대로 둔다
 @return 넣었으면 true. 허용한 기기로 가득 차 자리가 없으면 false
********************************************************************************************************************************/
bool AddDevice(DeviceList& list, const Device& d, bool allow, const std::string& name) {
    if (!list.known.count(d.mac) && list.known.size() >= kMaxKnown) {
        auto old = list.known.end();
        for (auto it = list.known.begin(); it != list.known.end(); ++it)
            if (!it->second.allow && (old == list.known.end() || it->second.time < old->second.time)) old = it;
        if (old == list.known.end()) return false;
        list.known.erase(old);
    }
    KnownDevice& k = list.known[d.mac];
    k.allow = allow; k.ip = d.ip; k.time = time(nullptr);
    if (const std::string n = CleanName(name); !n.empty()) k.name = n;
    return true;
}
/*************************************************************************************************
 아는 기기가 인쇄를 요청했을 때 마지막 IP와 시각을 기억한다. 파일에는 나중에 SaveTouched()가 쓴다.
 @param d 요청한 기기
 @return 없음
*************************************************************************************************/
void TouchDevice(const Device& d) {
    std::lock_guard lk(g_devMx);
    if (g_list.known.count(d.mac)) { g_touched[d.mac] = d; g_touchedAt[d.mac] = time(nullptr); }
}
/*************************************************************************
 기기 목록을 바꾸고 저장한다. 저장하지 못하면 바꾸지 않는다.
 @param file devices.ini 경로
 @param change 목록의 복사본을 바꾸는 함수. 바꾸면 안 되면 이유를 돌려준다
 @return 빈 문자열이면 성공. 아니면 change가 돌려준 이유나 "cannot save"
*************************************************************************/
std::string ChangeDevices(const std::wstring& file, const std::function<std::string(DeviceList&)>& change) {
    std::lock_guard one(g_changeMx);
    DeviceList list = Devices();
    if (std::string e = change(list); !e.empty()) return e;
    if (!Write(file, list)) { Log("기기 목록 저장 실패 (%lu)", GetLastError()); return "cannot save"; }
    std::lock_guard lk(g_devMx);
    g_list = std::move(list);
    return {};
}
/************************************************************************************
 기억해 둔 마지막 IP와 시각을 파일에 쓴다. 1분마다, 그리고 서비스를 끝낼 때 호출한다.
 @param file devices.ini 경로
 @return 없음
************************************************************************************/
void SaveTouched(const std::wstring& file) {
    std::map<std::string, Device> done;
    { std::lock_guard lk(g_devMx); done = g_touched; }
    if (done.empty() || !ChangeDevices(file, [](DeviceList&) { return std::string(); }).empty()) return;
    std::lock_guard lk(g_devMx);
    for (auto& [mac, d] : done) g_touched.erase(mac);       // 그 사이 다시 온 요청의 시각은 1분 안팎의 차이라 버려도 된다
}
/************************************************************************
 허용을 기다리는 최대 시간을 구한다.
 @param dir 데이터 폴더. 디버그 빌드의 테스트에서 시간을 줄이는 데만 쓴다
 @return 밀리초. 10분
************************************************************************/
unsigned long HoldMs([[maybe_unused]] const std::wstring& dir) {
#ifdef _DEBUG
    if (std::string v; TestValue(dir, "hold", v) && !v.empty()) return strtoul(v.c_str(), nullptr, 10);
#endif
    return 600000;
}
