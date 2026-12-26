// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/**********************************************************
 파일: src/raster.cpp
 기능: URF와 PWG Raster 문서의 압축을 풀어 그림으로 만든다.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
**********************************************************/
#include "raster.h"

#include <algorithm>
#include <cstring>

/***************************************
 빅 엔디언 32비트 정수를 읽는다.
 @param p 4바이트 이상 읽을 수 있는 주소
 @return 읽은 값
***************************************/
static uint32_t Be(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/***********************************************************************************
 파일 머리글로 형식을 구별하고 첫 페이지로 이동한다. Next()보다 먼저 한 번 호출한다.
 @return URF나 PWG Raster면 true, 아니면 false
***********************************************************************************/
bool RasterReader::Open() {
    if (n >= 12 && !memcmp(d, "UNIRAST", 8)) { o = 12; return true; }
    if (n >= 4 && !memcmp(d, "RaS2", 4)) { o = 4; pwg = true; return true; }
    return false;
}

/********************************************************************************
 다음 페이지의 압축을 풀어 비트맵으로 만든다.
 @param out 페이지 그림을 받는다. -1이 돌아오면 내용을 쓰면 안 된다
 @param wi 페이지 너비(인치)를 받는다
 @param hi 페이지 높이(인치)를 받는다
 @return 1: 페이지를 읽음, 0: 더 이상 없음, -1: 손상되었거나 지원하지 않는 데이터
********************************************************************************/
int RasterReader::Next(Bitmap& out, double& wi, double& hi) {
    const size_t hdr = pwg ? 1796 : 32;
    if (n - o < hdr) return 0;
    const uint8_t* h = d + o;
    o += hdr;
    uint32_t w, ht, bpp, xr, yr;
    bool inverted = false;       // K(검정) 색 공간: 0 = 흰색
    if (pwg) {
        xr = Be(h + 276); yr = Be(h + 280); w = Be(h + 372); ht = Be(h + 376); bpp = Be(h + 388);
        uint32_t cs = Be(h + 400);
        inverted = cs == 3;
    } else {
        bpp = h[0]; w = Be(h + 12); ht = Be(h + 16); xr = yr = Be(h + 20);
    }
    if (!xr || !yr || xr > 4800 || yr > 4800) xr = yr = 300;
    if (!w || !ht || w > 30000 || ht > 60000 || (uint64_t)w * ht > 250'000'000) return -1;
    if (bpp != 8 && bpp != 24 && bpp != 32 && !(bpp == 1 && pwg)) return -1;

    const size_t unit = bpp <= 8 ? 1 : bpp / 8, line = bpp == 1 ? (w + 7) / 8 : (size_t)w * unit;
    std::vector<uint8_t> row(line);
    out.w = (int)w; out.h = (int)ht;
    out.px.assign((size_t)w * ht * 4, 255);
    const uint8_t white = inverted ? 0 : 255;

    for (uint32_t y = 0; y < ht;) {
        if (o >= n) return -1;
        uint32_t rep = d[o++] + 1u;
        for (size_t x = 0; x < line;) {
            if (o >= n) return -1;
            uint8_t c = d[o++];
            if (c == 128) { std::fill(row.begin() + x, row.end(), white); break; }
            size_t left = line - x;
            if (c < 128) {
                if (n - o < unit) return -1;
                size_t cnt = std::min(left, (c + 1u) * unit);
                for (size_t k = 0; k < cnt; ++k) row[x + k] = d[o + k % unit];
                o += unit; x += cnt;
            } else {
                size_t bytes = (257u - c) * unit;
                if (n - o < bytes) return -1;
                size_t cnt = std::min(left, bytes);
                memcpy(&row[x], d + o, cnt);
                o += bytes; x += cnt;
            }
        }
        rep = std::min(rep, ht - y);
        uint8_t* dst = &out.px[(size_t)y * w * 4];
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r, g, b;
            if (bpp == 1) { bool on = row[x / 8] >> (7 - x % 8) & 1; r = g = b = on ? 255 : 0; }
            else if (bpp == 8) r = g = b = row[x];
            else if (bpp == 24) { r = row[x * 3]; g = row[x * 3 + 1]; b = row[x * 3 + 2]; }
            else {  // CMYK
                int k = 255 - row[x * 4 + 3];
                r = (uint8_t)((255 - row[x * 4]) * k / 255);
                g = (uint8_t)((255 - row[x * 4 + 1]) * k / 255);
                b = (uint8_t)((255 - row[x * 4 + 2]) * k / 255);
            }
            if (inverted) { r = 255 - r; g = 255 - g; b = 255 - b; }
            dst[x * 4] = b; dst[x * 4 + 1] = g; dst[x * 4 + 2] = r;
        }
        for (uint32_t k = 1; k < rep; ++k) memcpy(dst + (size_t)k * w * 4, dst, (size_t)w * 4);
        y += rep;
    }
    wi = (double)w / xr; hi = (double)ht / yr;
    return 1;
}
