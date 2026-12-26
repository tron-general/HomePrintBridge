// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*******************************************
 파일: tray/pipe.h
 기능: 서비스와 요청을 주고받는 함수의 선언.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
*******************************************/
#pragma once
#include <windows.h>
#include <string>

std::wstring Wide(const std::string& s);
std::string Utf8(const std::wstring& s);
std::string AskService(DWORD pid, const std::string& rq, std::wstring& error);
