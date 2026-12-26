// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*********************************************************************************
 파일: src/launcher.cpp
 기능: 로그인한 사용자 권한으로 작업 프로세스를 실행하고 출력을 서비스에 전달한다.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
*********************************************************************************/
#include "common.h"

#include <userenv.h>
#include <wtsapi32.h>

#include <thread>

/**************************************************************************************************
 명령줄 인자 하나를 따옴표로 감싼다. 인자마다 호출해 공백으로 이어 붙인다.
 CommandLineToArgvW 규칙에 맞는 인용. 문서 제목 등 네트워크에서 온 값이 다른 인자로 새지 않게 한다.
 @param a 인자 원문
 @return 따옴표와 역슬래시를 처리한 문자열
**************************************************************************************************/
static std::wstring Quote(const std::wstring& a) {
    std::wstring r = L"\""; size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { ++bs; continue; }
        r.append(c == L'"' ? bs * 2 + 1 : bs, L'\\');
        bs = 0; r += c;
    }
    r.append(bs * 2, L'\\');
    return r + L"\"";
}

/************************************************************************************************************
 작업 프로세스를 실행할 계정의 토큰을 구한다. 콘솔 세션, 활성 세션, 연결이 끊긴 세션 순으로 찾는다.
 서비스(LocalSystem)에서 사용할 사용자 토큰. 로그인한 사용자가 있으면 그 사용자의 네트워크 프린터까지 보인다.
 @param interactive 로그인한 사용자의 토큰이면 true, LocalService면 false를 받는다
 @return 토큰 핸들. 실패하면 nullptr이며 이유는 GetLastError(). 호출한 쪽에서 닫아야 한다
************************************************************************************************************/
static HANDLE UserToken(bool& interactive) {
    HANDLE t = nullptr;
    interactive = true;
    DWORD con = WTSGetActiveConsoleSessionId();
    if (con != 0xFFFFFFFF && WTSQueryUserToken(con, &t)) return t;
    WTS_SESSION_INFOW* si = nullptr; DWORD n = 0;
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &si, &n)) {
        for (auto want : {WTSActive, WTSDisconnected})
            for (DWORD i = 0; i < n && !t; ++i)
                if (si[i].State == want && si[i].SessionId != 0) WTSQueryUserToken(si[i].SessionId, &t);
        WTSFreeMemory(si);
        if (t) return t;
    }
    interactive = false;    // 아무도 로그인하지 않음: 권한이 낮은 LocalService로 로컬 프린터만 사용
    if (LogonUserW(L"LocalService", L"NT AUTHORITY", nullptr, LOGON32_LOGON_SERVICE, LOGON32_PROVIDER_DEFAULT, &t)) return t;
    return nullptr;
}

/***********************************************************************************************
 이 프로그램을 작업 프로세스로 다시 실행하고, 끝날 때까지 기다리며 표준 출력을 한 줄씩 전달한다.
 서비스로 실행 중이면 로그인한 사용자(없으면 LocalService) 권한으로 실행한다.
 @param args 명령줄 인자. 첫 항목은 "--worker-enum"이나 "--worker-print"
 @param stdinFile 표준 입력으로 넘길 파일 핸들. nullptr이면 빈 입력
 @param onLine 출력 한 줄(UTF-8, 줄바꿈 제외)마다 다른 스레드에서 호출된다
 @param idleMs 이 시간(ms) 동안 출력이 없으면 강제로 끝낸다
 @param cancel true로 바뀌면 강제로 끝낸다. nullptr이면 취소하지 않는다
 @param exitCode 프로세스의 종료 코드를 받는다. 실행하지 못했으면 바뀌지 않는다
 @return 스스로 끝났으면 true. 실행하지 못했거나 강제로 끝냈으면 false
***********************************************************************************************/
bool RunWorker(const std::vector<std::wstring>& args, HANDLE stdinFile,
               const std::function<void(const std::string&)>& onLine,
               DWORD idleMs, const std::atomic<bool>* cancel, DWORD& exitCode) {
    std::wstring exe = ExePath(), cmd = Quote(exe);
    for (auto& a : args) cmd += L" " + Quote(a);

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE in = stdinFile ? stdinFile : nul;
    SetHandleInformation(in, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    // 서비스가 비정상 종료해도 작업 프로세스가 남지 않게 한다. 만드는 순간부터 작업 개체에 넣어야 틈이 없다.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);

    // 필요한 핸들만 상속
    SIZE_T asz = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &asz);
    std::vector<char> ab(asz);
    HANDLE inherit[2] = {in, wr};
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = in; si.StartupInfo.hStdOutput = wr; si.StartupInfo.hStdError = wr;
    si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)ab.data();
    InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &asz);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof job, nullptr, nullptr);

    PROCESS_INFORMATION pi{};
    DWORD fl = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
    BOOL ok = FALSE; DWORD err = 0;
    if (g_isService) {
        bool interactive = false;
        HANDLE tok = UserToken(interactive);
        if (tok) {
            void* env = nullptr;
            CreateEnvironmentBlock(&env, tok, FALSE);
            wchar_t desk[] = L"winsta0\\default", none[] = L"";
            si.StartupInfo.lpDesktop = interactive ? desk : none;
            ok = CreateProcessAsUserW(tok, exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, fl, env, nullptr, &si.StartupInfo, &pi);
            err = GetLastError();
            if (env) DestroyEnvironmentBlock(env);
            CloseHandle(tok);
        } else err = GetLastError();
    } else {
        ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, fl, nullptr, nullptr, &si.StartupInfo, &pi);
        err = GetLastError();
    }
    DeleteProcThreadAttributeList(si.lpAttributeList);
    CloseHandle(wr); CloseHandle(nul);
    if (!ok) { CloseHandle(rd); CloseHandle(job); Log("작업 프로세스 실행 실패 (%lu)", err); return false; }

    std::atomic<ULONGLONG> last{GetTickCount64()};
    std::thread reader([&] {
        std::string buf; char b[4096]; DWORD n;
        while (ReadFile(rd, b, sizeof b, &n, nullptr) && n) {
            last = GetTickCount64();
            buf.append(b, n);
            for (size_t e; (e = buf.find('\n')) != buf.npos; buf.erase(0, e + 1)) {
                std::string l = buf.substr(0, e);
                if (!l.empty() && l.back() == '\r') l.pop_back();
                onLine(l);
            }
            if (buf.size() > 1'000'000) buf.clear();
        }
    });
    bool killed = false;
    while (WaitForSingleObject(pi.hProcess, 200) == WAIT_TIMEOUT) {
        if (g_stop || (cancel && *cancel) || GetTickCount64() - last > idleMs) {
            TerminateProcess(pi.hProcess, 99);
            WaitForSingleObject(pi.hProcess, 5000);
            killed = true;
            break;
        }
    }
    GetExitCodeProcess(pi.hProcess, &exitCode);
    // 문서 해석 프로세스까지 모두 끝난 뒤에 돌아가야 스풀 파일을 지울 수 있다
    TerminateJobObject(job, 99);
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION ai{};
    for (int i = 0; i < 500 && QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &ai, sizeof ai, nullptr) && ai.ActiveProcesses; ++i) Sleep(10);
    CloseHandle(job);
    reader.join();
    CloseHandle(rd); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return !killed;
}
