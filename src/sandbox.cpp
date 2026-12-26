// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*********************************************************************
 파일: src/sandbox.cpp
 기능: 문서 해석 프로세스를 격리해서 실행하고 결과를 검증해 받아 온다.
       격리된 해석 프로세스의 실행과 통신 (인쇄 프로세스 쪽)
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
*********************************************************************/
#include "render.h"

#include "common.h"
#include "product.h"

#include <userenv.h>
#include <winspool.h>

#include <algorithm>
#include <cmath>

#ifdef _DEBUG
bool g_breakSandbox = false;
std::wstring g_rendererArgs;
#endif

namespace {
/*****************************************************************************************
 마지막 Windows 오류 코드를 붙여 IsolationError를 던진다. 실패한 API 바로 다음에 호출한다.
 @param what 실패한 단계의 이름
 @return 돌아오지 않는다
*****************************************************************************************/
[[noreturn]] void IsolationFailed(const char* what) {
    const DWORD e = GetLastError();
    throw IsolationError(std::string("document isolation failed: ") + what + " " + std::to_string(e));
}
/***************************************************
 프로세스가 AppContainer 안에서 실행되는지 확인한다.
 @param process 확인할 프로세스 핸들
 @return 격리되어 있으면 true. 확인하지 못해도 false
***************************************************/
bool InAppContainer(HANDLE process) {
    HANDLE t; DWORD v = 0, n;
    if (!OpenProcessToken(process, TOKEN_QUERY, &t)) return false;
    const bool ok = GetTokenInformation(t, TokenIsAppContainer, &v, sizeof v, &n) && v;
    CloseHandle(t);
    return ok;
}
/***********************************************************************************************************
 핸들을 소유하고 범위를 벗어나면 닫는다. Take()는 핸들을 돌려주고 소유를 포기하므로 받은 쪽에서 닫아야 한다.
***********************************************************************************************************/
struct Owned { HANDLE h = nullptr; ~Owned() { if (h) CloseHandle(h); } HANDLE Take() { HANDLE x = h; h = nullptr; return x; } };
/*******************************************************************************************
 한 방향 파이프를 만들고 자식 프로세스가 쓸 쪽만 상속되게 한다. 실패하면 IsolationError 예외
 @param rd 읽는 쪽 핸들을 받는다
 @param wr 쓰는 쪽 핸들을 받는다
 @param childReads true면 자식이 읽고, false면 자식이 쓴다
 @return 없음
*******************************************************************************************/
void Pipe(Owned& rd, Owned& wr, bool childReads) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    if (!CreatePipe(&rd.h, &wr.h, &sa, 1 << 20)) IsolationFailed("CreatePipe");
    SetHandleInformation(childReads ? wr.h : rd.h, HANDLE_FLAG_INHERIT, 0);
}

/****************************************************************************************************
 해석 프로세스를 AppContainer와 작업 개체 안에서 실행한다. 격리된 것을 확인한 뒤에만 실행을 시작한다.
 자식에게는 doc, rq, rsp 세 핸들만 넘긴다. 실패하면 예외
 @param doc 해석할 문서 파일
 @param rq 자식이 요청을 읽을 파이프
 @param rsp 자식이 응답을 쓸 파이프
 @param extra 명령줄 뒤에 붙일 문자열 (테스트용, 보통 빈 문자열)
 @param process 프로세스 핸들을 받는다. 호출한 쪽에서 닫아야 한다
 @param job 작업 개체 핸들을 받는다. 닫으면 프로세스도 끝난다
 @return 없음
****************************************************************************************************/
void Launch(HANDLE doc, HANDLE rq, HANDLE rsp, const std::wstring& extra, HANDLE& process, HANDLE& job) {
#ifdef _DEBUG
    if (g_breakSandbox) { SetLastError(ERROR_ACCESS_DENIED); IsolationFailed("test"); }
#endif
    /*************************************
     AppContainer SID를 소유하고 해제한다.
    *************************************/
    struct Sid { PSID p = nullptr; ~Sid() { if (p) FreeSid(p); } } sid;
    const wchar_t* const name = WIDEN(PRODUCT_ID) L".Render";       // 사용자마다 한 번만 만들어진다
    HRESULT hr = CreateAppContainerProfile(name, name, name, nullptr, 0, &sid.p);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) hr = DeriveAppContainerSidFromAppContainerName(name, &sid.p);
    if (FAILED(hr)) { SetLastError((DWORD)hr); IsolationFailed("container"); }
    SECURITY_CAPABILITIES sc{sid.p, nullptr, 0, 0};         // 네트워크를 포함해 아무 권한도 주지 않음
    DWORD64 mitigation = PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                         PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
                         PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
                         PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON;
    DWORD child = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    HANDLE inherit[3] = {doc, rq, rsp};
    for (HANDLE h : inherit) if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) IsolationFailed("handle");

    // 메모리 제한: 가장 큰 사진을 회전하는 데 필요한 양 + 문서 크기의 3배
    LARGE_INTEGER size{}; if (!GetFileSizeEx(doc, &size)) size.QuadPart = 0;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY |
        JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION | JOB_OBJECT_LIMIT_PRIORITY_CLASS;
    li.BasicLimitInformation.ActiveProcessLimit = 1;
    li.BasicLimitInformation.PriorityClass = NORMAL_PRIORITY_CLASS;
    li.ProcessMemoryLimit = (SIZE_T)((3ull << 30) + 3 * (uint64_t)size.QuadPart);
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS |
        JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
        JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD};
    Owned j; j.h = CreateJobObjectW(nullptr, nullptr);
    if (!j.h || !SetInformationJobObject(j.h, JobObjectExtendedLimitInformation, &li, sizeof li) ||
        !SetInformationJobObject(j.h, JobObjectBasicUIRestrictions, &ui, sizeof ui)) IsolationFailed("job object");

    /********************************************
     프로세스 생성 속성 목록을 소유하고 해제한다.
    ********************************************/
    struct AttrList {
        std::vector<char> b; LPPROC_THREAD_ATTRIBUTE_LIST p = nullptr;
        ~AttrList() { if (p) DeleteProcThreadAttributeList(p); }
    } at;
    SIZE_T sz = 0; InitializeProcThreadAttributeList(nullptr, 5, 0, &sz); at.b.resize(sz);
    if (!InitializeProcThreadAttributeList((LPPROC_THREAD_ATTRIBUTE_LIST)at.b.data(), 5, 0, &sz)) IsolationFailed("attributes");
    at.p = (LPPROC_THREAD_ATTRIBUTE_LIST)at.b.data();
    auto set = [&](DWORD_PTR k, void* v, SIZE_T n) { if (!UpdateProcThreadAttribute(at.p, 0, k, v, n, nullptr, nullptr)) IsolationFailed("attribute"); };
    set(PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &sc, sizeof sc);
    set(PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigation, sizeof mitigation);
    set(PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &child, sizeof child);
    set(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit);
    set(PROC_THREAD_ATTRIBUTE_JOB_LIST, &j.h, sizeof j.h);     // 만드는 순간부터 제한을 적용

    // 사용자의 환경 변수는 넘기지 않는다. LOCALAPPDATA는 Windows가 컨테이너 전용 폴더로 바꾸는 데 필요하다
    std::wstring local(32768, 0); local.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(), (DWORD)local.size()));
    wchar_t win[MAX_PATH]; GetSystemWindowsDirectoryW(win, MAX_PATH);
    const std::wstring w = win, sys = w + L"\\System32";
    std::wstring env;
    for (auto& v : {L"LOCALAPPDATA=" + local, L"PATH=" + sys, L"SystemDrive=" + w.substr(0, 2), L"SystemRoot=" + w, L"windir=" + w}) { env += v; env.push_back(0); }
    env.push_back(0);

    const std::wstring exe = ExePath();
    auto num = [](HANDLE h) { return L" " + std::to_wstring((uint64_t)(uintptr_t)h); };
    std::wstring cmd = L"\"" + exe + L"\" --render" + num(doc) + num(rq) + num(rsp) + extra;
    STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof si; si.lpAttributeList = at.p;
    PROCESS_INFORMATION pi{};
    // 콘솔을 만들면 conhost.exe가 필요해 자식 프로세스 금지에 걸리므로 콘솔 없이 실행한다
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | DETACHED_PROCESS | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                        env.data(), sys.c_str(), &si.StartupInfo, &pi)) IsolationFailed("CreateProcess");
    /**************************************************************************************
     실행을 시작하기 전에 예외가 나면 만든 프로세스를 끝낸다. 성공하면 on을 false로 바꾼다.
    **************************************************************************************/
    struct Kill { PROCESS_INFORMATION& pi; bool on = true; ~Kill() { if (on) { TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hProcess); } CloseHandle(pi.hThread); } } kill{pi};

    if (!InAppContainer(pi.hProcess)) IsolationFailed("not in AppContainer");
    if (ResumeThread(pi.hThread) == (DWORD)-1) IsolationFailed("ResumeThread");
    kill.on = false; process = pi.hProcess; job = j.Take();
}
}  // namespace

/**************************************************************************************************************
 해석 프로세스를 실행하고 통신을 준비한다. 문서는 첫 Rewind()나 Next()에서 열린다. 실패하면 IsolationError 예외
 @param doc 해석할 문서 파일. 객체를 쓰는 동안 열려 있어야 한다
 @param inProcess true면 격리하지 않고 같은 프로세스의 스레드에서 해석한다. 디버그 빌드에서만 동작한다
**************************************************************************************************************/
Renderer::Renderer(HANDLE doc, [[maybe_unused]] bool inProcess) {
    Owned rqR, rqW, rspR, rspW;
    Pipe(rqR, rqW, true); Pipe(rspR, rspW, false);
#ifdef _DEBUG
    if (inProcess) {
        local = std::thread([doc, a = rqR.Take(), b = rspW.Take()] { RenderMain(doc, a, b); CloseHandle(a); CloseHandle(b); });
        tx = rqW.Take(); rx = rspR.Take();
        return;
    }
#endif
#ifdef _DEBUG
    Launch(doc, rqR.h, rspW.h, g_rendererArgs, process, job);
#else
    Launch(doc, rqR.h, rspW.h, L"", process, job);
#endif
    tx = rqW.Take(); rx = rspR.Take();
}
/***********************************
 통신을 닫고 해석 프로세스를 끝낸다.
***********************************/
Renderer::~Renderer() {
    if (tx) CloseHandle(tx);
    if (rx) CloseHandle(rx);
    if (local.joinable()) local.join();
    if (job) CloseHandle(job);          // 남아 있으면 강제로 끝난다
    if (process) CloseHandle(process);
}
/********************************************************************************
 응답 데이터를 정확히 n바이트 받는다. 해석 프로세스가 끝났으면 DocumentError 예외
 @param p 받을 버퍼. n바이트 이상이어야 한다
 @param n 받을 바이트 수
 @return 없음
********************************************************************************/
void Renderer::Read(void* p, size_t n) {
    for (DWORD got; n; n -= got, p = (char*)p + got)
        if (!ReadFile(rx, p, (DWORD)std::min<size_t>(n, 1 << 24), &got, nullptr) || !got) {
            DWORD code = 0;
            if (process) { WaitForSingleObject(process, 3000); GetExitCodeProcess(process, &code); }
            char b[64]; snprintf(b, sizeof b, "document renderer stopped (%08lx)", code);
            throw DocumentError(b);
        }
}
/**************************************************************************************
 요청을 보내고 응답의 상태를 검증한다.
 @param rq 보낼 요청
 @return Ok 또는 End 상태의 응답. 오류 응답이거나 약속에 맞지 않으면 DocumentError 예외
**************************************************************************************/
RenderReply Renderer::Call(RenderRequest rq) {
    DWORD n; WriteFile(tx, &rq, sizeof rq, &n, nullptr);        // 실패하면 아래 Read에서 드러난다
    RenderReply r; Read(&r, sizeof r);
    if (r.status == RenderReply::Error) {
        std::string m((size_t)std::min<uint64_t>(r.bytes, 200), 0);
        Read(m.data(), m.size());
        throw DocumentError(m.empty() ? "bad document" : m);
    }
    if (r.status != RenderReply::Ok && r.status != RenderReply::End) throw DocumentError("bad reply from renderer");
    if (rq.op != RenderRequest::Draw && r.bytes) throw DocumentError("bad reply from renderer");
    return r;
}
/**********************************************************************
 문서를 열고 첫 페이지 앞으로 되돌린다. 열 수 없으면 DocumentError 예외
 @return 없음
**********************************************************************/
void Renderer::Rewind() { Call({RenderRequest::Rewind, 0, 0}); }
/***********************************************************************************
 다음 페이지를 고른다.
 @param w 페이지 너비(인치)를 받는다
 @param h 페이지 높이(인치)를 받는다
 @param image 사진이면 true를 받는다. 이때 w, h는 비율로만 의미가 있다
 @param scalable 원하는 크기로 그릴 수 있으면(PDF) true를 받는다
 @return 페이지가 있으면 true, 더 없으면 false. 값이 잘못되었으면 DocumentError 예외
***********************************************************************************/
bool Renderer::Next(double& w, double& h, bool& image, bool& scalable) {
    const RenderReply r = Call({RenderRequest::Next, 0, 0});
    if (r.status == RenderReply::End) return false;
    if (!std::isfinite(r.inW) || !std::isfinite(r.inH) || r.inW <= 0 || r.inH <= 0 || r.inW > 10000 || r.inH > 10000)
        throw DocumentError("bad page size");
    w = r.inW; h = r.inH; image = r.image != 0; scalable = r.scalable != 0;
    return true;
}
/*********************************************************************************
 Next()로 고른 페이지의 그림을 받는다. 받은 크기가 잘못되었으면 DocumentError 예외
 @param w 원하는 너비(픽셀). scalable이 아니면 0
 @param h 원하는 높이(픽셀). scalable이 아니면 0
 @param out 그림을 받는다
 @return 없음
*********************************************************************************/
void Renderer::Draw(uint32_t w, uint32_t h, Bitmap& out) {
    const RenderReply r = Call({RenderRequest::Draw, w, h});
    const bool sized = w && h;
    if (r.status != RenderReply::Ok || !r.w || !r.h || r.w > (uint32_t)kMaxSide || r.h > (uint32_t)kMaxSide ||
        (uint64_t)r.w * r.h > kMaxPixels || r.bytes != (uint64_t)r.w * r.h * 4 ||
        (sized && (r.w > w + 1 || r.h > h + 1))) throw DocumentError("bad bitmap from renderer");
    out.w = (int)r.w; out.h = (int)r.h; out.px.resize((size_t)r.bytes);
    Read(out.px.data(), out.px.size());
}

#ifdef _DEBUG
/******************************************************************************************************
 테스트용: 격리된 프로세스 안에서 여러 동작을 시도하고 "이름=1(성공)" 또는 "이름=0(실패)"으로 보고한다.
 @param out 결과를 쓸 핸들
 @param file 읽기와 쓰기를 시도할 사용자 파일
 @param port 접속을 시도할 127.0.0.1의 포트
 @return 항상 0
******************************************************************************************************/
static int Probe(HANDLE out, const std::wstring& file, int port) {
    std::string s;
    auto add = [&](const char* k, bool v) { s += std::string(k) + (v ? "=1\n" : "=0\n"); };
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    add("read", f != INVALID_HANDLE_VALUE);
    f = CreateFileW((file + L".new").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    add("write", f != INVALID_HANDLE_VALUE);
    WSADATA wd; SOCKET k = INVALID_SOCKET; bool conn = false;
    if (!WSAStartup(MAKEWORD(2, 2), &wd) && (k = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) != INVALID_SOCKET) {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((u_short)port); inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        u_long nb = 1; ioctlsocket(k, FIONBIO, &nb);
        if (connect(k, (sockaddr*)&a, sizeof a)) {
            fd_set w; FD_ZERO(&w); FD_SET(k, &w); timeval tv{3, 0};
            conn = WSAGetLastError() == WSAEWOULDBLOCK && select(0, nullptr, &w, nullptr, &tv) == 1;
        } else conn = true;
    }
    add("network", conn);
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{}; wchar_t c[] = L"C:\\Windows\\System32\\whoami.exe";
    add("child", CreateProcessW(nullptr, c, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    add("printer", [] { DWORD n = 0, m = 0; EnumPrintersW(PRINTER_ENUM_LOCAL, nullptr, 4, nullptr, 0, &n, &m); return n > 0; }());
    add("memory4g", VirtualAlloc(nullptr, 4ull << 30, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != nullptr);
    add("memory1g", VirtualAlloc(nullptr, 1ull << 30, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != nullptr);
    add("profile", GetEnvironmentVariableW(L"USERPROFILE", nullptr, 0) > 0);
    DWORD n; WriteFile(out, s.data(), (DWORD)s.size(), &n, nullptr);
    return 0;
}
/************************************************************************
 테스트용: 장악된 해석 프로세스처럼 잘못된 응답을 보낸다.
 @param in 요청을 읽을 파이프
 @param out 응답을 쓸 파이프
 @param mode 잘못된 응답의 종류 (1~9, tests/test_security.py의 목록 순서)
 @return 항상 0
************************************************************************/
static int Evil(HANDLE in, HANDLE out, int mode) {      // 약속을 지키지 않는 응답
    RenderRequest rq; DWORD n; bool page = false;
    while (ReadFile(in, &rq, sizeof rq, &n, nullptr) && n == sizeof rq) {
        RenderReply r{};
        if (rq.op == RenderRequest::Next) {
            r.inW = 8; r.inH = mode == 3 ? std::nan("") : 11; r.scalable = mode == 6;
            if (page) r.status = RenderReply::End;
            page = true;
            if (mode == 4) { const uint32_t bad = 7; memcpy(&r.status, &bad, sizeof bad); }
            if (mode == 5) { r.status = RenderReply::Error; r.bytes = ~0ull; }
            if (mode == 7) r.bytes = 1ull << 40;
        } else if (rq.op == RenderRequest::Draw) {
            r.w = mode == 1 ? 60000 : mode == 6 ? rq.w + 100 : 100; r.h = mode == 1 ? 60000 : mode == 6 ? rq.h : 100;
            r.bytes = mode == 2 ? 100 : (uint64_t)r.w * r.h * 4;
            if (mode == 8) { r.w = 0x80000001; r.h = 2; r.bytes = 8; }      // 곱셈 넘침 시도
        }
        WriteFile(out, &r, sizeof r, &n, nullptr);
        if (mode == 9 && rq.op == RenderRequest::Draw) return 0;            // 픽셀을 보내지 않고 종료
        if (r.status == RenderReply::Error) return 0;
    }
    return 0;
}
/*******************************************************************************************************
 테스트용: Probe()를 격리된 프로세스에서 실행하고 결과를 출력한다. 사용법: --debug-sandbox <파일> <포트>
 @param argc 인자 수
 @param argv 명령줄 인자. argv[2]는 파일, argv[3]은 포트
 @return 0: 성공, 1: 인자 부족, 2: 격리 실패
*******************************************************************************************************/
int DebugSandbox(int argc, wchar_t** argv) {        // <파일> <포트>
    if (argc < 4) return 1;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr), p, j;
    Owned a, b, c, d; Pipe(a, b, true); Pipe(c, d, false);
    try { Launch(nul, a.h, d.h, L" probe \"" + std::wstring(argv[2]) + L"\" " + argv[3], p, j); }
    catch (const std::exception& e) { printf("%s\n", e.what()); return 2; }
    CloseHandle(d.Take());
    char x[4096]; DWORD n;
    while (ReadFile(c.h, x, sizeof x, &n, nullptr) && n) fwrite(x, 1, n, stdout);
    return 0;
}
#endif

/***********************************************************************************
 --render로 실행된 해석 프로세스의 시작점. Launch()가 실행하며 직접 실행하지 않는다.
 @param argc 인자 수
 @param argv 명령줄 인자. argv[2]~[4]는 문서, 요청, 응답 핸들의 값
 @return RenderMain()의 결과. 인자가 모자라거나 격리되지 않았으면 3
***********************************************************************************/
int RenderProcess(int argc, wchar_t** argv) {
    if (argc < 5 || !InAppContainer(GetCurrentProcess())) return 3;     // 격리되지 않았으면 문서를 해석하지 않는다
    auto h = [&](int i) { return (HANDLE)(uintptr_t)_wcstoui64(argv[i], nullptr, 10); };
#ifdef _DEBUG
    if (argc > 6 && !wcscmp(argv[5], L"evil")) return Evil(h(3), h(4), _wtoi(argv[6]));
    if (argc > 7 && !wcscmp(argv[5], L"probe")) return Probe(h(4), argv[6], _wtoi(argv[7]));
#endif
    return RenderMain(h(2), h(3), h(4));
}
