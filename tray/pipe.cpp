// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/************************************************************************************************
 파일: tray/pipe.cpp
 기능: 명명된 파이프로 서비스에 요청을 보내고 답을 받는다. 프린터 설정과 기기 목록에서 함께 쓴다.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
************************************************************************************************/
#include "pipe.h"

#include "../src/control.h"

/*********************************
 UTF-8 문자열을 UTF-16으로 바꾼다.
 @param s 바꿀 문자열
 @return UTF-16 문자열
*********************************/
std::wstring Wide(const std::string& s) {
    std::wstring r(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), (int)r.size());
    return r;
}
/*******************************
 UTF-16 문자열을 UTF-8로 바꾼다.
 @param s 바꿀 문자열
 @return UTF-8 문자열
*******************************/
std::string Utf8(const std::wstring& s) {
    std::string r(WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), r.data(), (int)r.size(), nullptr, nullptr);
    return r;
}

/***********************************************************************************************************
 서비스에 요청 하나를 보내고 답을 받는다. 상대가 정말 서비스인지 프로세스 ID로 확인한다. 최대 약 7초 걸린다.
 @param pid 서비스의 프로세스 ID
 @param rq 요청 (src/server.cpp의 SettingsRequest(), DeviceRequest() 참고)
 @param error 실패했을 때 화면에 보일 이유를 받는다
 @return 답. 실패하면 빈 문자열
***********************************************************************************************************/
std::string AskService(DWORD pid, const std::string& rq, std::wstring& error) {
    const std::wstring name = kPipePrefix + std::to_wstring(pid);
    HANDLE p = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 20 && p == INVALID_HANDLE_VALUE; ++i) {
        // 가짜 상대가 이 사용자의 권한을 빌려 쓰지 못하게 한다 (SECURITY_IDENTIFICATION)
        p = CreateFileW(name.c_str(), kPipeAccess, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (p == INVALID_HANDLE_VALUE) { if (GetLastError() != ERROR_PIPE_BUSY) break; Sleep(100); }
    }
    if (p == INVALID_HANDLE_VALUE) {
        error = GetLastError() == ERROR_FILE_NOT_FOUND ? L"실행 중인 서비스가 이 기능을 지원하지 않습니다. 최신 설치 파일로 다시 설치해 주세요."
                                                       : L"서비스에 연결하지 못했습니다. (오류 " + std::to_wstring(GetLastError()) + L")";
        return {};
    }
    std::string r; ULONG server = 0; DWORD mode = PIPE_READMODE_MESSAGE, n = 0;
    OVERLAPPED o{}; o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (GetNamedPipeServerProcessId(p, &server) && server == pid && SetNamedPipeHandleState(p, &mode, nullptr, nullptr)) {
        r.resize(1 << 20);
        const BOOL ok = TransactNamedPipe(p, (void*)rq.data(), (DWORD)rq.size(), r.data(), (DWORD)r.size(), nullptr, &o);
        if (ok || GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(o.hEvent, 5000) != WAIT_OBJECT_0) CancelIoEx(p, &o);
            if (!GetOverlappedResult(p, &o, &n, TRUE)) n = 0;
        }
        r.resize(n);
    }
    CloseHandle(o.hEvent); CloseHandle(p);
    if (r.empty()) error = L"서비스가 응답하지 않습니다.";
    return r;
}
