# 문서

- [HomePrintBridge_Manual_ko.pdf](HomePrintBridge_Manual_ko.pdf): 그림으로 보는 사용설명서 (글꼴: IBM Plex Sans KR, Noto Sans KR. SIL Open Font License 1.1)

## 참고 표준 문서

이 프로젝트는 아래 공개 표준을 기준으로 구현했습니다. 각 문서의 저작권은 발행 기관에 있습니다.

| 파일 | 내용 | 관련 소스 |
|---|---|---|
| rfc8010.txt | IPP/1.1 인코딩과 전송 | src/ipp.cpp |
| rfc8011.txt | IPP/1.1 모델과 동작 | src/server.cpp |
| rfc3380.txt | IPP 작업/프린터 속성 설정 (배경 자료) | - |
| rfc6762.txt | Multicast DNS | src/mdns.cpp |
| rfc6763.txt | DNS 기반 서비스 검색(DNS-SD) | src/mdns.cpp |
| rfc2782.txt | DNS SRV 레코드 | src/mdns.cpp |
| rfc9110.txt, rfc9112.txt | HTTP 의미, HTTP/1.1 | src/server.cpp |
| pwg5100.7-job-extensions.pdf | IPP 작업 확장 (media-col 등) | src/server.cpp |
| pwg5100.12-ipp-2x.pdf | IPP 2.0/2.1/2.2 | src/server.cpp |
| pwg5100.13-driver-replacement.pdf | IPP 드라이버 대체 확장 (print-scaling 등) | src/worker.cpp |
| pwg5100.14-ipp-everywhere.pdf | IPP Everywhere 1.1 | src/server.cpp |
| pwg5101.1-media-names.pdf | 용지 표준 이름 2.1 | src/server.cpp |
| pwg5102.4-pwg-raster.pdf | PWG Raster 형식 | src/raster.cpp |
| rfc3510.txt | ipp URL 형식 | src/server.cpp |
| rfc3995.txt | IPP 이벤트 알림 (printer-state-change-time 정의) | src/server.cpp |
| rfc4034.txt | DNS NSEC 레코드 형식 | src/mdns.cpp |
| rfc4122.txt | UUID 형식 (printer-uuid) | src/server.cpp |
| rfc9111.txt | HTTP 캐시 (Cache-Control) | src/server.cpp |
| pwg5100.2-output-bin.pdf | IPP output-bin 속성 | src/server.cpp |
| pwg5100.19-implementors-guide.pdf | IPP 구현 지침 (작업 생성 요청 처리 등) | src/server.cpp |
| pwg5100.16-transaction-based-printing.pdf | 승인을 기다리는 작업의 상태 이유 (job-held-for-review) | src/server.cpp |
| pwg5100.11-enterprise-printing.pdf | 작업 보류와 해제 (job-held-for-authorization과의 구분, 배경 자료) | - |

출처: rfc-editor.org, ftp.pwg.org

라이선스 문제로 포함하지 않은 문서와 공식 링크는 [external-documents.md](external-documents.md)에 있습니다.

안드로이드 기본 인쇄 서비스는 별도 표준 문서 없이 위의 IPP와 DNS-SD를 사용합니다. 동작 확인용 공개 소스(코드는 가져오지 않음):
https://android.googlesource.com/platform/packages/services/BuiltInPrintService/
