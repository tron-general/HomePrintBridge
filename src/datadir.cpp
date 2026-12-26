// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***************************************************************************************************
 파일: src/datadir.cpp
 기능: 데이터 폴더를 관리자만 바꿀 수 있는 상태로 준비한다.
       데이터 폴더의 소유자와 권한 확인. 일반 사용자도 %ProgramData% 아래에 폴더를 만들 수 있으므로,
       설치 전에 같은 이름의 폴더, 링크, 파일을 미리 놓아 둔 경우를 막는다.
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-25  OwnerSid(): 기기 목록 파일의 권한에도 쓰도록 공개
***************************************************************************************************/
#include "datadir.h"

#include "common.h"

#include <aclapi.h>
#include <sddl.h>

#include <vector>

#ifdef _DEBUG
bool g_dataDirTestOwner = false;
#endif

/*********************************************************************************************************
 데이터 폴더의 소유자로 지정할 계정을 구한다.
 @return SID 문자열. 보통 Administrators이고, 디버그 빌드에서 g_dataDirTestOwner가 켜져 있으면 현재 사용자
*********************************************************************************************************/
std::wstring OwnerSid() {
#ifdef _DEBUG
    if (g_dataDirTestOwner) {
        HANDLE t; BYTE b[256]; DWORD n; LPWSTR s = nullptr; std::wstring r;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
            if (GetTokenInformation(t, TokenUser, b, sizeof b, &n) && ConvertSidToStringSidW(((TOKEN_USER*)b)->User.Sid, &s)) { r = s; LocalFree(s); }
            CloseHandle(t);
        }
        return r;
    }
#endif
    return L"S-1-5-32-544";     // Administrators
}

namespace {
/**********************************************************************************
 파일 핸들을 소유하고 범위를 벗어나면 닫는다. if (!f)로 열기에 실패했는지 확인한다.
**********************************************************************************/
struct Handle {
    /*************************************************************
     핸들의 소유권을 받는다.
     @param x CreateFileW 등의 결과. INVALID_HANDLE_VALUE여도 된다
    *************************************************************/
    HANDLE h; explicit Handle(HANDLE x) : h(x) {}
    /***********************
     유효한 핸들이면 닫는다.
    ***********************/
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    Handle(const Handle&) = delete; Handle& operator=(const Handle&) = delete;
    /*************************
     핸들이 유효한지 확인한다.
     @return 열려 있으면 true
    *************************/
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};
/********************************************************************************************************************
 GetSecurityInfo 등이 할당한 보안 설명자를 소유하고 해제한다. dacl과 owner는 sd 안을 가리키므로 따로 해제하지 않는다.
********************************************************************************************************************/
struct Descriptor {
    PSECURITY_DESCRIPTOR sd = nullptr; PACL dacl = nullptr; PSID owner = nullptr;
    /***********************
     보안 설명자를 해제한다.
    ***********************/
    ~Descriptor() { if (sd) LocalFree(sd); }
};

/*************************************************************************
 관리자 수준의 계정인지 확인한다.
 @param sid 확인할 계정. nullptr이면 false
 @return SYSTEM, Administrators, TrustedInstaller 또는 OwnerSid()이면 true
*************************************************************************/
bool Trusted(PSID sid) {
    if (!sid) return false;
    LPWSTR s = nullptr;
    if (!ConvertSidToStringSidW(sid, &s)) return false;
    const std::wstring v = s; LocalFree(s);
    return v == L"S-1-5-18" || v == L"S-1-5-32-544" || v == OwnerSid() ||       // SYSTEM, Administrators
           v == L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464";   // TrustedInstaller
}
/*************************************************************************
 권한 목록에서 관리자 수준의 계정만 내용을 바꿀 수 있는지 확인한다.
 신뢰하지 않는 계정에 쓰기, 삭제, 권한 변경을 허용하는 항목이 있으면 false
 @param dacl 확인할 권한 목록. nullptr이면 모두에게 열린 것이므로 false
 @return 다른 계정에는 읽기와 실행만 허용되어 있으면 true
*************************************************************************/
bool OnlyTrustedWrite(PACL dacl) {
    if (!dacl) return false;    // NULL DACL = 모두에게 모든 권한
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        ACE_HEADER* a = nullptr;
        if (!GetAce(dacl, i, (void**)&a)) return false;
        if (a->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (a->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        auto* e = (ACCESS_ALLOWED_ACE*)a;
        const DWORD read = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE | GENERIC_READ | GENERIC_EXECUTE;
        if ((e->Mask & ~read) && !Trusted((PSID)&e->SidStart)) return false;
    }
    return true;
}
/************************************************************************************************
 파일이나 폴더를 연다. 다른 프로그램의 읽기, 쓰기, 삭제를 막지 않는다.
 @param p 경로
 @param access 필요한 접근 권한 (예: READ_CONTROL)
 @return 핸들. 실패하면 INVALID_HANDLE_VALUE이며 이유는 GetLastError(). 호출한 쪽에서 닫아야 한다
************************************************************************************************/
HANDLE Open(const std::wstring& p, DWORD access) {      // 링크를 따라가지 않고 그 자체를 연다
    return CreateFileW(p.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}
/**************************************************************************************************************
 Inspect()의 결과. Ok: 믿을 수 있음, Missing: 없음, Untrusted: 다른 사용자가 바꿀 수 있음, Error: 확인하지 못함
**************************************************************************************************************/
enum class Check { Ok, Missing, Untrusted, Error };
/*****************************************************************
 파일이나 폴더의 종류, 링크 여부, 소유자, 권한을 확인한다.
 @param p 확인할 경로
 @param wantDir true면 폴더, false면 파일이어야 한다
 @param err 열거나 조회하지 못했을 때의 Windows 오류 코드를 받는다
 @return 확인 결과. Error면 err를 본다
*****************************************************************/
Check Inspect(const std::wstring& p, bool wantDir, DWORD& err) {
    Handle f(Open(p, READ_CONTROL | FILE_READ_ATTRIBUTES));
    if (!f) {
        err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? Check::Missing : err == ERROR_ACCESS_DENIED ? Check::Untrusted : Check::Error;
    }
    BY_HANDLE_FILE_INFORMATION fi; Descriptor d;
    if (!GetFileInformationByHandle(f.h, &fi)) { err = GetLastError(); return Check::Error; }
    err = GetSecurityInfo(f.h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &d.owner, nullptr, &d.dacl, nullptr, &d.sd);
    if (err) return Check::Error;
    const bool dir = fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    if (dir != wantDir || (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || (!dir && fi.nNumberOfLinks > 1) ||
        !Trusted(d.owner) || !OnlyTrustedWrite(d.dacl)) return Check::Untrusted;
    return Check::Ok;
}
/**************************************************************************
 믿을 수 없는 항목의 이름 뒤에 ".untrusted-시각"을 붙여 치워 둔다.
 지우지 않고 이름만 바꾼다. 링크는 대상이 아니라 링크 자체의 이름이 바뀐다.
 @param p 치울 파일이나 폴더
 @param note 바뀐 경로를 덧붙인다. 여러 개면 쉼표로 구분한다
 @return 0이면 성공, 아니면 Windows 오류 코드
**************************************************************************/
DWORD Quarantine(const std::wstring& p, std::wstring& note) {
    FILETIME t; GetSystemTimeAsFileTime(&t);
    const std::wstring to = p + L".untrusted-" + std::to_wstring((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime);
    if (!MoveFileExW(p.c_str(), to.c_str(), 0)) return GetLastError();
    note += (note.empty() ? L"" : L", ") + to;
    return 0;
}
/*************************************************************************************************
 지정한 권한을 가진 폴더를 준비한다.
 처음부터 보안 설명자를 지정해 만든다. 이미 있으면 확인하고, 믿을 수 없으면 격리한 뒤 새로 만든다.
 @param p 폴더 경로
 @param sddl 적용할 소유자와 권한 (SDDL 문자열)
 @param note 격리한 항목의 경로를 덧붙인다
 @return 0이면 성공, 아니면 Windows 오류 코드. 실패하면 폴더를 쓰면 안 된다
*************************************************************************************************/
DWORD SecureDir(const std::wstring& p, const std::wstring& sddl, std::wstring& note) {
    Descriptor want; BOOL a, b;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &want.sd, nullptr)) return GetLastError();
    GetSecurityDescriptorDacl(want.sd, &a, &want.dacl, &b);
    GetSecurityDescriptorOwner(want.sd, &want.owner, &b);
    for (int i = 0; i < 5; ++i) {
        DWORD err = 0;
        switch (Inspect(p, true, err)) {
        case Check::Error: return err;
        case Check::Untrusted: if ((err = Quarantine(p, note)) != 0) return err; [[fallthrough]];
        case Check::Missing: {
            SECURITY_ATTRIBUTES sa{sizeof sa, want.sd, FALSE};
            if (!CreateDirectoryW(p.c_str(), &sa) && GetLastError() != ERROR_ALREADY_EXISTS) return GetLastError();
            continue;       // 만든 결과도 다시 확인한다
        }
        case Check::Ok: {
            Handle f(Open(p, READ_CONTROL | WRITE_DAC));
            if (!f) return GetLastError();
            return SetSecurityInfo(f.h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, want.dacl, nullptr);
        }
        }
    }
    return ERROR_ACCESS_DENIED;     // 누군가 계속 다시 만들고 있음
}
}  // namespace

/***************************************************************************************************************************
 데이터 폴더와 spool 폴더를 안전한 권한으로 준비하고 안의 파일을 검사한다. 관리자 권한으로 로그나 설정을 열기 전에 호출한다.
 @param d 데이터 폴더 경로
 @param note 격리한 항목의 경로를 받는다. 비어 있으면 격리한 것이 없다
 @return 0이면 성공, 아니면 Windows 오류 코드. 실패하면 폴더를 쓰면 안 된다
***************************************************************************************************************************/
unsigned long PrepareDataDir(const std::wstring& d, std::wstring& note) {
    const std::wstring own = OwnerSid(), admins = L"O:" + own + L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;" + own + L")";
    if (DWORD e = SecureDir(d, admins + L"(A;OICI;GRGX;;;BU)", note)) return e;
    if (DWORD e = SecureDir(d + L"\\spool", admins, note)) return e;
    // 폴더를 잠근 뒤에 안의 파일을 확인한다
    std::vector<std::pair<std::wstring, bool>> items;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((d + L"\\*").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    do {
        const std::wstring n = fd.cFileName;
        if (n != L"." && n != L".." && n.find(L".untrusted-") == n.npos)
            items.push_back({d + L"\\" + n, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    for (auto& [p, dir] : items) {
        DWORD err = 0;
        switch (Inspect(p, dir, err)) {
        case Check::Error: return err;
        case Check::Untrusted: if ((err = Quarantine(p, note)) != 0) return err; break;
        default: break;
        }
    }
    return 0;
}

/**********************************************************************************
 관리자만 바꿀 수 있는 파일(폴더)인지 확인한다. 내용을 읽거나 지우기 전에 호출한다.
 @param path 확인할 경로
 @param dir true면 폴더, false면 파일이어야 한다
 @return 링크가 아니고 믿을 수 있으면 true. 없거나 확인하지 못해도 false
**********************************************************************************/
bool TrustedItem(const std::wstring& path, bool dir) {
    DWORD err = 0;
    return Inspect(path, dir, err) == Check::Ok;
}
