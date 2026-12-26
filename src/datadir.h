// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***********************************************
 파일: src/datadir.h
 기능: 데이터 폴더 준비와 권한 확인 함수의 선언.
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-25  OwnerSid() 선언 추가
***********************************************/
#pragma once
#include <string>
// 데이터 폴더를 관리자만 쓸 수 있는 상태로 준비한다. 다른 사용자가 미리 만들어 둔 폴더나 파일은 이름을 바꿔 격리하고 쓰지 않는다.
// 0: 성공. 아니면 Windows 오류 코드이며, 이때는 폴더를 사용하면 안 된다. note에는 격리한 항목을 적는다.
unsigned long PrepareDataDir(const std::wstring& dir, std::wstring& note);
bool TrustedItem(const std::wstring& path, bool dir);     // 링크가 아니고 관리자만 바꿀 수 있는 파일(폴더)인지
std::wstring OwnerSid();      // 데이터 폴더의 소유자로 지정하는 계정 (Administrators)
#ifdef _DEBUG
extern bool g_dataDirTestOwner;     // 테스트용: 관리자 대신 현재 사용자를 소유자로 인정
#endif
