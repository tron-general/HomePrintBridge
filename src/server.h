// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/******************************************************************
 파일: src/server.h
 기능: 서버의 시작과 종료, 켜기/끄기, 프린터 목록 갱신 함수의 선언.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
******************************************************************/
#pragma once
#include "common.h"
const char* PaperMax(const std::vector<std::pair<int, int>>& media);     // TXT 레코드의 PaperMax 값
bool ServerStart(const Config& cfg);
void ServerRefresh();     // 사용자 로그인/로그오프 시 프린터 목록 즉시 갱신
void ServerEnable(bool on);   // 프린터 공유 켜기/끄기. 상태는 데이터 폴더에 저장되어 재시작 후에도 유지
void ServerStop();
