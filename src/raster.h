// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/****************************************************************
 파일: src/raster.h
 기능: 비트맵 자료형과 RasterReader 클래스의 선언.
       Apple URF(image/urf) / PWG Raster(image/pwg-raster) 디코더
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
****************************************************************/
#pragma once
#include <cstdint>
#include <vector>

/***********************************************
 32비트 비트맵. px의 크기는 w * h * 4바이트이다.
***********************************************/
struct Bitmap {
    int w = 0, h = 0;
    std::vector<uint8_t> px;     // BGRA, 위에서 아래로
};

/******************************************************************************
 메모리에 있는 URF 또는 PWG Raster 문서를 한 페이지씩 읽는다.
 사용법: 만든 뒤 Open()이 true면, Next()가 1을 돌려주는 동안 반복해서 호출한다.
******************************************************************************/
class RasterReader {
public:
    /********************************************************************************
     읽을 문서를 지정한다. 데이터를 복사하지 않으므로 객체를 쓰는 동안 유지해야 한다.
     @param data 문서의 시작 주소
     @param size 문서의 바이트 수
    ********************************************************************************/
    RasterReader(const uint8_t* data, size_t size) : d(data), n(size) {}
    bool Open();                                    // 헤더 확인
    // 1: 페이지 읽음, 0: 끝, -1: 손상된 데이터
    int Next(Bitmap& out, double& widthIn, double& heightIn);
private:
    const uint8_t* d; size_t n, o = 0; bool pwg = false;
};
