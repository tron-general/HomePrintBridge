// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***************************************************
 파일: src/upgrade.h
 기능: OLD_ID 서비스 정리와 설정 옮기기 함수의 선언.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
***************************************************/
#pragma once
#include <windows.h>
#include <string>
// 이름을 바꾸기 전 버전(OLD_ID)에서 업그레이드할 때 쓰는 함수. 0: 성공, 아니면 Windows 오류 코드
unsigned long StopOldService(SC_HANDLE scm);        // 없으면 성공
unsigned long DeleteOldService(SC_HANDLE scm);
// config.ini와 꺼짐 상태를 옮긴다. 관리자만 쓸 수 있었던 파일만 옮기며, 새 폴더에 config.ini가 있으면 아무것도 하지 않는다.
// 옮기지 않은 것이 있으면 이유를 note에 적는다.
unsigned long MigrateData(const std::wstring& from, const std::wstring& to, std::wstring& note);
void RemoveOldData(const std::wstring& dir);        // 이전 프로그램이 만든 파일만 삭제
