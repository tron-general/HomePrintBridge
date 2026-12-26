// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***********************************************************************************************************************
 파일: src/render.h
 기능: 문서 해석 프로세스와 주고받는 자료형, Renderer 클래스의 선언.
       문서 해석(PDF, JPEG, URF, PWG)을 권한이 없는 별도 프로세스에서 실행한다.
         인쇄 프로세스(로그인한 사용자 권한) <-- 파이프 --> 해석 프로세스(AppContainer: 네트워크, 사용자 파일 접근 불가)
       해석 프로세스가 공격자에게 장악되었다고 가정하고, 인쇄 프로세스는 받은 값을 모두 검증한다.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
***********************************************************************************************************************/
#pragma once
#include <windows.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include "raster.h"

constexpr uint64_t kMaxPixels = 250'000'000;
constexpr int kMaxSide = 60000, kMaxPages = 10000;

/******************************************************************************
 인쇄 프로세스가 해석 프로세스에 보내는 요청. 이 구조체를 그대로 파이프에 쓴다.
******************************************************************************/
struct RenderRequest { enum : uint32_t { Rewind = 1, Next, Draw } op; uint32_t w, h; };   // Draw: PDF를 그릴 크기
/****************************************************************************************************
 해석 프로세스의 응답. 이 구조체 뒤에 bytes만큼 데이터가 따라온다. 받는 쪽은 모든 값을 검증해야 한다.
****************************************************************************************************/
struct RenderReply {
    enum : uint32_t { Ok = 0, End = 1, Error = 2 } status;
    uint32_t w, h;                  // Draw: 비트맵 크기
    uint32_t image, scalable;       // Next: 사진인지, 원하는 크기로 그릴 수 있는지(PDF)
    uint32_t reserved;
    double inW, inH;                // Next: 페이지 크기(인치)
    uint64_t bytes;                 // 뒤따르는 데이터: 오류 문구 또는 픽셀
};

/******************************************************
 문서를 해석할 수 없을 때의 예외. what()에 이유가 있다.
******************************************************/
struct DocumentError : std::runtime_error { using runtime_error::runtime_error; };      // 문서가 잘못됨
/**************************************************************************************
 격리된 프로세스를 만들지 못했을 때의 예외. 문서 문제가 아니며, 이때는 인쇄하지 않는다.
**************************************************************************************/
struct IsolationError : std::runtime_error { using runtime_error::runtime_error; };     // 격리 실행 실패

/***********************************************************************************************************************
 격리된 해석 프로세스를 실행하고 페이지를 비트맵으로 받아 온다. 인쇄 프로세스에서 쓴다.
 사용법: 만든 뒤 Rewind()로 문서를 열고, Next()가 true인 동안 Draw()로 그림을 받는다. Rewind()하면 처음부터 다시 읽는다.
 모든 함수는 문서가 잘못되면 DocumentError를 던진다. 던진 뒤에는 객체를 다시 쓸 수 없다.
***********************************************************************************************************************/
class Renderer {        // 인쇄 프로세스 쪽
public:
    explicit Renderer(HANDLE doc, bool inProcess = false);     // inProcess는 디버그 빌드에서만 동작
    ~Renderer();
    void Rewind();
    bool Next(double& inW, double& inH, bool& image, bool& scalable);
    void Draw(uint32_t w, uint32_t h, Bitmap& out);     // w, h: scalable일 때 원하는 크기
private:
    RenderReply Call(RenderRequest rq);
    void Read(void* p, size_t n);
    HANDLE tx = nullptr, rx = nullptr, process = nullptr, job = nullptr;
    std::thread local;
};

int RenderMain(HANDLE doc, HANDLE rq, HANDLE rsp);      // 해석 프로세스 쪽
int RenderProcess(int argc, wchar_t** argv);            // --render
#ifdef _DEBUG
extern bool g_breakSandbox;                             // 테스트용: 격리 실패 흉내
extern std::wstring g_rendererArgs;                      // 테스트용: "evil N"이면 장악된 해석 프로세스 흉내
int DebugSandbox(int argc, wchar_t** argv);             // 테스트용: 격리된 프로세스가 무엇을 할 수 있는지 출력
#endif
