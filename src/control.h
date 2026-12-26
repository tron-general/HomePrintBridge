// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*************************************************************
 파일: src/control.h
 기능: 서비스 이름과 켜기/끄기 제어 코드의 정의.
       서비스와 알림 영역 프로그램이 함께 쓰는 값
 버전: 1.1.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.1.0  2026-12-25  프린터 설정용 파이프 이름과 접근 권한 추가
*************************************************************/
#pragma once
#include "product.h"
inline constexpr wchar_t kService[] = WIDEN(PRODUCT_ID);
inline constexpr unsigned long kControlOff = 128, kControlOn = 129;     // 사용자 정의 서비스 제어 코드
// 프린터 설정을 주고받는 명명된 파이프. 뒤에 서비스의 프로세스 ID를 붙인다.
inline constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\" WIDEN(PRODUCT_ID) L".";
// 읽기와 쓰기에 필요한 최소 권한. 같은 이름의 파이프를 새로 만드는 권한(0x4)은 뺐다.
inline constexpr unsigned long kPipeAccess = 0x12019b;
