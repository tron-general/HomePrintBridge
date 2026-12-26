// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/******************************************************************************
 파일: src/upgrade.cpp
 기능: OLD_ID 이름으로 등록된 서비스를 정리하고 설정을 새 데이터 폴더로 옮긴다.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
******************************************************************************/
#include "upgrade.h"

#include "common.h"
#include "datadir.h"
#include "product.h"

namespace {
/**********************************************
 서비스 핸들을 소유하고 범위를 벗어나면 닫는다.
**********************************************/
struct Svc { SC_HANDLE h; ~Svc() { if (h) CloseServiceHandle(h); } };
/*******************************************************************************************************
 OLD_ID 이름의 서비스를 열고 실행 파일 이름까지 맞는지 확인한다.
 @param m 서비스 관리자 핸들
 @param access 추가로 필요한 서비스 접근 권한
 @param s 연 서비스 핸들을 받는다. 실패해도 nullptr이 아니면 호출한 쪽에서 닫아야 한다
 @return 0이면 성공, ERROR_SERVICE_DOES_NOT_EXIST면 없음, ERROR_SERVICE_EXISTS면 이름만 같은 다른 서비스
*******************************************************************************************************/
DWORD OpenOld(SC_HANDLE m, DWORD access, SC_HANDLE& s) {
    s = OpenServiceW(m, WIDEN(OLD_ID), access | SERVICE_QUERY_CONFIG);
    if (!s) return GetLastError();
    std::vector<BYTE> b(8192); DWORD n;     // 이름만 같은 다른 회사의 서비스는 건드리지 않는다
    if (!QueryServiceConfigW(s, (QUERY_SERVICE_CONFIGW*)b.data(), (DWORD)b.size(), &n)) return GetLastError();
    const std::string path = Lower(ToUtf8(((QUERY_SERVICE_CONFIGW*)b.data())->lpBinaryPathName));
    return path.find(Lower("\\" OLD_ID ".exe")) == path.npos ? ERROR_SERVICE_EXISTS : 0;
}
}  // namespace

/********************************************************************************
 OLD_ID 서비스를 중지하고 끝날 때까지 최대 30초 기다린다. 관리자 권한이 필요하다.
 @param m 서비스 관리자 핸들
 @return 0이면 중지했거나 서비스가 없음, 아니면 Windows 오류 코드
********************************************************************************/
unsigned long StopOldService(SC_HANDLE m) {
    Svc s{};
    if (DWORD e = OpenOld(m, SERVICE_STOP | SERVICE_QUERY_STATUS, s.h)) return e == ERROR_SERVICE_DOES_NOT_EXIST ? 0 : e;
    SERVICE_STATUS st{};
    ControlService(s.h, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 120; ++i) {
        if (!QueryServiceStatus(s.h, &st)) return GetLastError();
        if (st.dwCurrentState == SERVICE_STOPPED) return 0;
        Sleep(250);
    }
    return ERROR_SERVICE_REQUEST_TIMEOUT;
}
/****************************************************************
 OLD_ID 서비스의 등록을 지운다. StopOldService() 다음에 호출한다.
 @param m 서비스 관리자 핸들
 @return 0이면 지웠거나 서비스가 없음, 아니면 Windows 오류 코드
****************************************************************/
unsigned long DeleteOldService(SC_HANDLE m) {
    Svc s{};
    if (DWORD e = OpenOld(m, DELETE, s.h)) return e == ERROR_SERVICE_DOES_NOT_EXIST ? 0 : e;
    if (DeleteService(s.h) || GetLastError() == ERROR_SERVICE_MARKED_FOR_DELETE) return 0;
    return GetLastError();
}

/*******************************************************************************************************
 from 폴더의 config.ini와 꺼짐 상태를 to 폴더로 옮겨 쓴다. to는 PrepareDataDir()로 준비되어 있어야 한다.
 @param from 원본 데이터 폴더. 여기 있는 파일은 지우지 않는다
 @param to 대상 데이터 폴더. config.ini가 이미 있으면 아무것도 하지 않는다
 @param note 관리자 외의 사용자가 바꿀 수 있어 옮기지 않은 항목의 경로를 덧붙인다
 @return 0이면 성공(건너뛴 경우 포함), 아니면 Windows 오류 코드
*******************************************************************************************************/
unsigned long MigrateData(const std::wstring& from, const std::wstring& to, std::wstring& note) {
    auto exists = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
    auto skip = [&](const std::wstring& p) {
        if (exists(p)) note += (note.empty() ? L"" : L", ") + p;
        return false;
    };
    const std::wstring src = from + L"\\config.ini", dst = to + L"\\config.ini";
    if (exists(dst)) return 0;
    if (!TrustedItem(from, true)) { skip(from); return 0; }
    if (TrustedItem(from + L"\\disabled", false) || skip(from + L"\\disabled")) {
        HANDLE h = CreateFileW((to + L"\\disabled").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return GetLastError();
        CloseHandle(h);
    }
    if (!TrustedItem(src, false)) { skip(src); return 0; }
    HANDLE f = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    std::string s(1 << 20, 0); DWORD n = 0;
    const BOOL ok = ReadFile(f, s.data(), (DWORD)s.size(), &n, nullptr);
    DWORD e = ok ? 0 : GetLastError();
    CloseHandle(f);
    if (e) return e;
    s.resize(n);
    // 안내 문구(# 줄)에 적힌 이전 이름만 바꾸고 설정값은 그대로 둔다
    const std::string old = OLD_ID;
    for (size_t a = 0; a < s.size();) {
        size_t end = std::min(s.find('\n', a), s.size());
        if (size_t p = s.compare(a, 3, "\xEF\xBB\xBF") ? a : a + 3; p < s.size() && s[p] == '#')
            for (size_t i; (i = s.find(old, a)) < end; end += sizeof(PRODUCT_ID) - 1 - old.size()) s.replace(i, old.size(), PRODUCT_ID);
        a = end + 1;
    }
    f = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    if (!WriteFile(f, s.data(), (DWORD)s.size(), &n, nullptr) || n != s.size()) e = ERROR_WRITE_FAULT;
    CloseHandle(f);
    if (e) DeleteFileW(dst.c_str());
    return e;
}

/********************************************************************************************************************************
 OLD_ID 데이터 폴더에서 이름을 아는 파일만 지우고, 비었으면 폴더도 지운다. MigrateData()가 끝나고 새 서비스가 실행된 뒤 호출한다.
 @param d 지울 데이터 폴더. 믿을 수 없는 폴더면 건드리지 않는다
 @return 없음
********************************************************************************************************************************/
void RemoveOldData(const std::wstring& d) {
    if (!TrustedItem(d, true)) return;
    for (auto* n : {L"config.ini", L"disabled", L"mdns_names.txt", L"status.txt", L"status.txt.tmp",
                    WIDEN(OLD_ID) L".log", WIDEN(OLD_ID) L".log.old"})
        if (TrustedItem(d + L"\\" + n, false)) DeleteFileW((d + L"\\" + n).c_str());
    const std::wstring sp = d + L"\\spool";
    if (TrustedItem(sp, true)) {
        WIN32_FIND_DATAW fd; HANDLE f = FindFirstFileW((sp + L"\\*.dat").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do DeleteFileW((sp + L"\\" + fd.cFileName).c_str()); while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        RemoveDirectoryW(sp.c_str());
    }
    RemoveDirectoryW(d.c_str());        // 다른 파일이 남아 있으면 지워지지 않는다
}
