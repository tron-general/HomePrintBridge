// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/**********************************************************************
 파일: src/common.cpp
 기능: 문자열 변환, 로그, 설정 파일 읽기 등 여러 곳에서 함께 쓰는 기능.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
**********************************************************************/
#include "common.h"

#include "product.h"

#include <shlobj.h>

#include <algorithm>
#include <cstdarg>
#include <fstream>
#include <sstream>

std::atomic<bool> g_stop{false};
HANDLE g_stopEvent = nullptr;
bool g_isService = false;

/*********************************************************************************************
 UTF-16 문자열을 UTF-8로 바꾼다. Windows API에서 받은 문자열을 로그나 네트워크로 보낼 때 쓴다.
 @param s 바꿀 문자열
 @return UTF-8 문자열. s가 비어 있으면 빈 문자열
*********************************************************************************************/
std::string ToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n, nullptr, nullptr);
    return r;
}
/****************************************************************************************
 UTF-8 문자열을 UTF-16으로 바꾼다. 네트워크에서 받은 문자열을 Windows API에 넘길 때 쓴다.
 @param s 바꿀 문자열
 @return UTF-16 문자열. s가 비어 있으면 빈 문자열
****************************************************************************************/
std::wstring ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring r(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), n);
    return r;
}
/********************************************************************************
 영문 대문자만 소문자로 바꾼다. 대소문자를 가리지 않고 비교할 때 양쪽에 적용한다.
 @param s 바꿀 문자열 (UTF-8의 한글 등은 그대로 둔다)
 @return 바꾼 문자열
********************************************************************************/
std::string Lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}
/*******************************************
 앞뒤의 공백, 탭, 줄바꿈을 없앤다.
 @param s 원본 문자열
 @return 다듬은 문자열. 공백뿐이면 빈 문자열
*******************************************/
std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
/**********************************************
 이 PC의 DNS 호스트 이름을 구한다.
 @return UTF-8 이름. 구하지 못하면 "windows-pc"
**********************************************/
std::string HostName() {
    wchar_t b[256]; DWORD n = 256;
    if (!GetComputerNameExW(ComputerNameDnsHostname, b, &n) || !n) return "windows-pc";
    return ToUtf8(std::wstring(b, n));
}
/*******************************************************************************************************
 FNV-1a 해시를 계산한다. 프린터 ID처럼 다시 실행해도 같은 값이 필요할 때 쓴다. 보안 용도로 쓰면 안 된다.
 @param s 해시할 데이터
 @param h 시작값. 생략하면 표준 초기값이고, 다른 값을 주면 다른 해시가 나온다
 @return 64비트 해시
*******************************************************************************************************/
uint64_t Fnv64(const std::string& s, uint64_t h) {
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

static std::mutex g_logMutex;
static std::wstring g_logFile;
static bool g_logEcho = false;

/******************************************************************
 로그를 남길 곳을 정한다. 다른 스레드를 만들기 전에 한 번 호출한다.
 @param file 로그 파일 경로. 비어 있으면 파일에 쓰지 않는다
 @param echo true면 표준 출력에도 쓴다
 @return 없음
******************************************************************/
void LogOpen(const std::wstring& file, bool echo) { g_logFile = file; g_logEcho = echo; }

/**************************************************************************************************************
 시각을 붙여 로그 한 줄을 남긴다. 여러 스레드에서 불러도 된다. 파일이 5MB를 넘으면 .old로 바꾸고 새로 시작한다.
 @param fmt printf 형식 문자열(UTF-8). 완성된 문장이 2047바이트를 넘으면 잘린다
 @param ... fmt에 넣을 값
 @return 없음
**************************************************************************************************************/
void Log(const char* fmt, ...) {
    char msg[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    for (char* p = msg; *p; ++p) if ((unsigned char)*p < 32) *p = ' ';  // 로그 줄 위조 방지
    SYSTEMTIME t; GetLocalTime(&t);
    char line[2200];
    int n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d  %s\r\n", t.wYear, t.wMonth,
                     t.wDay, t.wHour, t.wMinute, t.wSecond, msg);
    std::lock_guard lk(g_logMutex);
    if (g_logEcho) { fwrite(line, 1, n, stdout); fflush(stdout); }
    if (g_logFile.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(g_logFile.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 5'000'000)
        MoveFileExW(g_logFile.c_str(), (g_logFile + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    HANDLE h = CreateFileW(g_logFile.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(h, line, n, &w, nullptr);
    CloseHandle(h);
}

/*******************************************
 실행 중인 이 프로그램의 전체 경로를 구한다.
 @return exe 파일 경로
*******************************************/
std::wstring ExePath() {
    std::wstring b(32768, 0);
    b.resize(GetModuleFileNameW(nullptr, b.data(), (DWORD)b.size()));
    return b;
}
/*************************************************************************************
 서비스의 데이터 폴더 경로를 구한다. 폴더를 만들지는 않는다 (PrepareDataDir가 만든다).
 @return %ProgramData%\HomePrintBridge 경로
*************************************************************************************/
std::wstring DataDir() {
    PWSTR p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r + L"\\" WIDEN(PRODUCT_ID);
}

/***************************************************************
 '|'로 구분한 프린터 이름 목록을 나눈다.
 @param v 설정값 (예: "프린터 A|프린터 B")
 @return 앞뒤 공백을 없애고 소문자로 바꾼 이름들. 빈 항목은 뺀다
***************************************************************/
static std::vector<std::string> SplitList(const std::string& v) {
    std::vector<std::string> r; std::stringstream ss(v); std::string x;
    while (std::getline(ss, x, '|')) if (!(x = Trim(x)).empty()) r.push_back(Lower(x));
    return r;
}

/***************************************************************************************
 config.ini를 읽어 멤버에 반영한다. 파일이 없거나 값이 잘못된 항목은 현재 값을 유지한다.
 @param file 설정 파일 경로 (UTF-8, "이름=값" 형식)
 @return 없음
***************************************************************************************/
void Config::Load(const std::wstring& file) {
    std::ifstream f(file.c_str());
    std::string line; bool first = true;
    while (std::getline(f, line)) {
        if (first && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        first = false;
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        size_t e = line.find('=');
        if (e == std::string::npos) continue;
        std::string k = Lower(Trim(line.substr(0, e))), v = Trim(line.substr(e + 1));
        int n = atoi(v.c_str());
        if (k == "port" && n > 0 && n < 65536) port = n;
        else if (k == "max_dpi" && n > 0) maxDpi = std::clamp(n, 72, 1200);
        else if (k == "max_job_mb" && n > 0) maxJobMb = std::min(n, 2000);
        else if (k == "max_spool_mb" && n > 0) maxSpoolMb = n;
        else if (k == "min_free_mb" && n >= 0) minFreeMb = n;
        else if (k == "include") include = SplitList(v);
        else if (k == "exclude") exclude = SplitList(v);
        else if (k == "interface") iface = v;
    }
}
