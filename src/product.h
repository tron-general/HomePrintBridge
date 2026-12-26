// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***********************************************************************************************************************
 파일: src/product.h
 기능: 제품 이름, 저작권, 라이선스, 소스 코드 주소의 정의.
       제품 이름은 여기에만 적는다 (리소스 파일에서도 사용). 설치 스크립트는 installer/HomePrintBridge.iss 맨 위에 있다.
 버전: 1.0.1

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
 1.0.1  2026-12-26  PRODUCT_SOURCE_URL: 공개 저장소 주소 입력
***********************************************************************************************************************/
#define PRODUCT_NAME "HomePrint Bridge"     // 화면에 보이는 이름
#define PRODUCT_ID   "HomePrintBridge"      // 서비스, 데이터 폴더, 방화벽 규칙, 창과 뮤텍스 이름
#define PRODUCT_TRAY "HomePrintTray"
#define PRODUCT_HOST "homeprint-"           // mDNS 호스트 이름의 앞부분
#define OLD_ID       "AirPrintBridge"       // 이름을 바꾸기 전 버전. 업그레이드할 때만 사용
#define PRODUCT_COPYRIGHT "Copyright (C) 2026 keunsoolee"
#define PRODUCT_LICENSE   "AGPL-3.0-only"
#ifndef PRODUCT_SOURCE_URL
#define PRODUCT_SOURCE_URL "https://github.com/tron-general/HomePrintBridge"  // 공개 저장소 주소. 비어 있으면 화면에 링크를 표시하지 않는다
#endif
#define WIDEN2(x) L##x
#define WIDEN(x) WIDEN2(x)
