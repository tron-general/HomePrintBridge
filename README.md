# HomePrint Bridge 1.1.0

Windows에 연결된 프린터를 iPhone, iPad, Mac(AirPrint 호환)과 Android에서 쓸 수 있게 하는 Windows 서비스입니다.
C++와 Windows 내장 기능만 사용하며 다른 런타임을 설치할 필요가 없습니다.

## 설치

그림을 보며 따라 하려면 [사용설명서 (PDF)](Docs/HomePrintBridge_Manual_ko.pdf)를 보세요.

[HomePrintBridge_Setup_1.1.0.exe](dist/HomePrintBridge_Setup_1.1.0.exe)를 내려받아 실행하면 서비스 등록, 자동 시작, 방화벽 규칙(같은 네트워크만 허용)까지 처리됩니다.
Windows 10 1809 이상 64비트가 필요합니다. PC와 아이폰은 같은 네트워크(공유기)에 있어야 합니다.

내려받은 파일이 손상되지 않았는지는 PowerShell에서 MD5로 확인할 수 있습니다. 결과가 [MD5 파일](dist/HomePrintBridge_Setup_1.1.0.exe.md5)의 값과 같아야 합니다.

    Get-FileHash .\HomePrintBridge_Setup_1.1.0.exe -Algorithm MD5

- 켜기/끄기: 화면 오른쪽 아래 알림 영역의 프린터 아이콘을 누르면 창이 열립니다. 아이콘이 안 보이면 `^`(숨겨진 아이콘)를 누르세요.
- 상태 확인: 시작 메뉴의 "프린터 공유 상태 보기" 또는 http://localhost:631/
- 제거: Windows 설정 > 앱에서 HomePrint Bridge 제거

## 켜기와 끄기

- 끄면 휴대폰에서 프린터가 사라지고 631 포트가 닫힙니다. 이미 접수된 인쇄는 끝까지 나옵니다.
- 끈 상태는 PC를 다시 시작해도 유지됩니다.
- 아이콘을 오른쪽 단추로 누르면 켜기/끄기와 아이콘 종료를 할 수 있습니다. 아이콘을 종료해도 서비스는 계속 실행됩니다.
- 이 PC에 로그인한 사용자는 관리자가 아니어도 켜고 끌 수 있습니다. 서비스 설정 변경과 중지는 관리자만 할 수 있습니다.

## 새 기기 허용

처음 보는 휴대폰이 인쇄하면 바로 인쇄하지 않고 Windows 알림으로 묻습니다. 알림을 누르면 "기기 목록" 창이 열리고, 거기서 허용하면 인쇄합니다.

- 허용한 기기는 다음부터 묻지 않고 인쇄합니다. 거부한 기기도 목록에 남지만, 다시 인쇄를 요청하면 또 묻습니다.
- 알림을 놓쳤으면 알림 영역 아이콘의 주황색 점과 창의 "기기 목록 (1)" 단추로 알 수 있습니다. 10분 안에 답하지 않으면 그 작업은 취소됩니다.
- "기기 목록"에서 언제든 허용과 거부를 바꾸고, 이름을 고치거나 지울 수 있습니다. 허용을 거부로 바꾸면 아직 시작하지 않은 작업은 보류하고 다시 묻습니다.
- 아무도 로그인하지 않았으면 물어볼 수 없으므로 새 기기의 작업은 기다리다가 취소되고, 허용한 기기는 그대로 인쇄됩니다.
- 이 PC에 로그인한 사용자는 관리자가 아니어도 허용하고 거부할 수 있습니다.
- 묻지 않고 모두 인쇄하려면 "기기 목록"에서 "허용한 기기만 인쇄"를 끄세요.

기기는 네트워크 카드 주소(MAC)로 구분하므로 IP가 바뀌어도 다시 묻지 않습니다. 다음 한계가 있습니다.

- MAC은 위조할 수 있어 비밀번호와 같은 수준의 보호는 아닙니다. 기기가 알린 이름도 사실이 아닐 수 있습니다.
- 휴대폰의 "비공개 Wi-Fi 주소"나 임의 MAC이 바뀌면(네트워크를 지우고 다시 연결한 경우 등) 새 기기로 보고 다시 묻습니다.
- 일부 와이파이 확장기 뒤의 기기들은 같은 MAC으로 보여 함께 허용될 수 있습니다.
- MAC을 알 수 없는 기기(다른 서브넷 등)의 인쇄는 거절합니다.

목록은 `C:\ProgramData\HomePrintBridge\devices.ini`에 저장되며 관리자만 읽을 수 있습니다. 파일이 손상되면 모든 기기를 허용하지 않은 상태로 시작합니다.
프로그램을 제거하면 이 파일도 지웁니다.

## 프린터별 설정

알림 영역의 프린터 아이콘을 눌러 창을 열고, 프린터 이름 옆의 "설정"을 누릅니다. 여기서 고른 값이 휴대폰에 알리는 정보가 됩니다.

| 항목 | 휴대폰에 보내는 IPP 필드 |
|---|---|
| 일반 프린터, 포토 프린터, 겸용 | `printer-kind` |
| 들어 있는 용지 크기, 기본 크기 | `media-ready`, `media-col-ready`, `media-default` |
| 용지 종류, 기본 종류 | `media-type-supported`, `media-col-default` |
| 인쇄 품질, 기본 품질 | `print-quality-supported`, `print-quality-default` |
| 고품질은 600dpi로 인쇄 | `printer-resolution-supported`, `urf-supported` |
| 컬러, 양면 | `print-color-mode-supported`, `sides-supported` |

- 일반이나 포토를 고르면 알맞은 용지와 품질이 미리 선택되고, 이어서 바꿀 수 있습니다.
- 휴대폰에서 고른 용지 종류와 품질은 인쇄할 때 프린터 드라이버에 적용됩니다. 드라이버가 용지 종류를 알려 주지 않는 프린터는
  Windows 인쇄 기본 설정의 용지 종류로 인쇄합니다.
- 어떤 메뉴를 보여 줄지는 휴대폰이 정합니다. 바꾼 설정이 휴대폰에 보이기까지 시간이 걸릴 수 있습니다.
- 여백 없는 인쇄는 지원하지 않습니다.
- 설정은 이 PC의 모든 사용자에게 똑같이 적용되고, `C:\ProgramData\HomePrintBridge\printers.ini`에 저장됩니다.
  이 PC에 로그인한 사용자는 관리자가 아니어도 바꿀 수 있습니다.

## 서비스 설정

`C:\ProgramData\HomePrintBridge\config.ini`를 관리자 권한 메모장으로 수정한 뒤 `HomePrintBridge` 서비스를 다시 시작합니다.

| 항목 | 기본값 | 설명 |
|---|---|---|
| port | 631 | IPP 포트 |
| max_dpi | 300 | 렌더링 해상도 상한 ("고품질은 600dpi로 인쇄"를 켠 프린터는 고품질에서 600) |
| max_job_mb | 500 | 문서 최대 크기 |
| max_spool_mb | 2048 | 접수 중이거나 대기 중인 문서 전체의 최대 크기 |
| min_free_mb | 1024 | 디스크 여유 공간이 이보다 적으면 새 문서를 받지 않음 |
| include | (비움) | 이 프린터만 공유. 여러 대는 `\|`로 구분 |
| exclude | (비움) | 공유하지 않을 프린터 |

`include`가 비어 있으면 PDF, 팩스, OneNote 같은 가상 프린터를 뺀 모든 프린터를 공유합니다.
로그는 같은 폴더의 `HomePrintBridge.log`에 있습니다.

## 알아둘 점

- `\\다른PC\프린터` 형태의 네트워크 프린터는 Windows 사용자별 설정이라, 누군가 로그인해 있을 때만 공유됩니다.
  로그인 전에는 이 PC에 직접 설치된 프린터만 보입니다.
- 인쇄 데이터는 암호화하지 않고(IPP) 비밀번호도 없습니다. 인쇄할 수 있는 기기는 위의 "새 기기 허용"으로 정합니다.
- 문서 제목과 사용자 이름은 보낸 기기에만 보이고, 작업 취소도 보낸 기기에서만 됩니다.
- 웹 주소는 이 PC의 IP, `localhost`, PC 이름만 받습니다. 다른 이름으로 접속하면 거부합니다(421).

## 빌드

Visual Studio 2022(C++)와 Inno Setup 6이 필요합니다.

    powershell -ExecutionPolicy Bypass -File build.ps1

결과물은 `dist` 폴더에 생깁니다.

## 구조

| 파일 | 역할 |
|---|---|
| src/main.cpp | 서비스 진입점, 등록/제거 |
| src/mdns.cpp | mDNS/DNS-SD 광고 |
| src/server.cpp, src/ipp.cpp | HTTP/IPP 서버, 작업 대기열 |
| src/devices.cpp | 기기 구분(MAC)과 허용/거부 목록 |
| src/settings.cpp | 프린터별 설정의 검사와 저장 |
| src/launcher.cpp | 로그인한 사용자 권한으로 작업 프로세스 실행 |
| src/worker.cpp | 프린터 조회와 인쇄 |
| src/sandbox.cpp, src/render.cpp, src/raster.cpp | 격리된 프로세스에서 PDF/URF/PWG/JPEG 해석 |
| src/datadir.cpp, src/upgrade.cpp | 데이터 폴더 준비와 권한 확인 |
| tray/ | 알림 영역 아이콘, 켜기/끄기 창, 기기 목록 창, 프린터 설정 창 |
| installer/ | Inno Setup 설치 스크립트 |
| Docs/ | 사용설명서, 참고한 공개 표준 문서 |

소스 주석에 나오는 `tests`, `.vscode`는 개발용 폴더로, 이 저장소에는 넣지 않았습니다.

## 버그 신고와 참여

- 버그는 이 저장소의 [Issues](https://github.com/tron-general/HomePrintBridge/issues)에 알려 주세요. Windows 버전, 프린터 모델, 휴대폰 기종과 문제가 생기는 순서를 함께 적어 주시면 도움이 됩니다.
- 로그를 붙일 때는 기기 이름, IP 주소, 문서 제목 같은 개인정보를 지워 주세요. Issues는 누구나 볼 수 있습니다.
- 지금은 버그 신고만 받습니다. 코드 제안(Pull Request)은 받지 않습니다.

## 변경 이력

- 1.1.0 (2026-12-26)
  - 프린터별 설정: 프린터마다 휴대폰에 알릴 종류, 용지, 품질, 해상도를 고를 수 있습니다.
  - 새 기기 허용과 기기 목록: 처음 보는 기기의 인쇄는 허용한 뒤에 나옵니다. 목록에서 허용, 거부, 이름을 관리합니다.
- 1.0.0 (2026-12-25): 최초 배포

## 라이선스

Copyright (C) 2026 keunsoolee

직접 작성한 코드(src, tray, installer, 빌드 스크립트)에는 GNU Affero General Public License 버전 3(AGPL-3.0-only)이 적용됩니다.
전문은 `LICENSE`(설치 폴더에서는 `LICENSE.txt`)에 있습니다. 상업적으로도 사용할 수 있지만, 프로그램을 배포하거나 고친 버전을
네트워크로 이용하게 하면 해당 소스 코드도 같은 라이선스로 제공해야 합니다.

다음은 각자의 조건을 따릅니다.

- `Docs`의 RFC와 PWG 문서: 각 발행 기관의 조건
- 프로그램에 포함된 제3자 소프트웨어: `THIRD-PARTY-NOTICES.txt`

## 상표

AirPrint는 Apple Inc.의 상표입니다. 이 제품은 Apple과 관련이 없으며 Apple의 보증이나 후원을 받지 않습니다.
