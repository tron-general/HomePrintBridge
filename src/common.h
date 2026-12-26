// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***********************************************
 파일: src/common.h
 기능: 공통 함수, 설정 자료형, 전역 변수의 선언.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
***********************************************/
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

std::string  ToUtf8(const std::wstring& s);
std::wstring ToWide(const std::string& s);
std::string  Lower(std::string s);
std::string  Trim(const std::string& s);
std::string  HostName();
uint64_t     Fnv64(const std::string& s, uint64_t seed = 1469598103934665603ull);

void LogOpen(const std::wstring& file, bool echo);
void Log(const char* fmt, ...);

/*************************************************************************************************
 config.ini의 설정값. 기본값으로 만든 뒤 dir을 정하고 Load()로 파일을 읽어 ServerStart()에 넘긴다.
*************************************************************************************************/
struct Config {
    std::wstring dir;                  // 로그/스풀이 저장되는 폴더
    int port = 631;                    // IPP 표준 포트
    int maxDpi = 300;
    int maxJobMb = 500;
    int maxSpoolMb = 2048;             // 접수 중이거나 대기 중인 문서 전체의 최대 크기
    int minFreeMb = 1024;              // 디스크에 남겨 둘 최소 여유 공간
    std::vector<std::string> include;  // 비어 있지 않으면 이 프린터만 공유
    std::vector<std::string> exclude;
    std::string iface;                 // 특정 IPv4 주소로만 동작 (비우면 전체)
    std::wstring outDir;               // 테스트용: 인쇄 결과를 파일로 저장할 폴더
    void Load(const std::wstring& file);
};
std::wstring ExePath();
std::wstring DataDir();                // %ProgramData%\HomePrintBridge

extern std::atomic<bool> g_stop;
extern HANDLE g_stopEvent;
extern bool g_isService;

// 작업(worker) 프로세스를 실행하고 표준 출력을 한 줄씩 전달한다.
// 서비스로 실행 중이면 로그인한 사용자(없으면 LocalService) 권한으로 실행한다.
bool RunWorker(const std::vector<std::wstring>& args, HANDLE stdinFile,
               const std::function<void(const std::string&)>& onLine,
               DWORD idleTimeoutMs, const std::atomic<bool>* cancel, DWORD& exitCode);

int WorkerEnum();
int WorkerPrint(int argc, wchar_t** argv);
