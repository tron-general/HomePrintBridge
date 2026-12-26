# 포함하지 않은 외부 문서

아래 문서는 재배포를 허락하는 문구가 없거나 일반에 공개된 규격이 아니어서 이 저장소에 파일로 넣지 않았습니다.
필요하면 발행 기관의 공식 링크에서 직접 확인하세요. 각 문서의 저작권은 발행 기관에 있습니다.

## 링크로만 제공하는 문서

| 문서 | 발행 | 링크 | 포함하지 않은 이유 |
|---|---|---|---|
| Bonjour Printing Specification 1.2.1 | Apple | [PDF](https://developer.apple.com/bonjour/printing-specification/bonjourprinting-1.2.1.pdf) | "All rights reserved"이며 재배포 허락 문구가 없음 |

## 공개된 규격이 없는 항목

| 항목 | 참고 링크 | 설명 |
|---|---|---|
| AirPrint | [AirPrint 소개](https://support.apple.com/en-us/102895), [MFi Program](https://mfi.apple.com/) | 일반에 공개된 규격 문서가 없음 |
| URF (`image/urf`) | 없음 | AirPrint에서 쓰는 래스터 형식. 일반에 공개된 규격 문서가 없음 |

## 소스 작성 원칙

- 위 문서의 문장, 표, 예제를 소스, 주석, 테스트, 문서에 옮기지 않습니다.
- 같은 내용이 공개 표준에 있으면 공개 표준을 근거로 구현하고, 주석에도 그 표준을 적습니다.
- 위 문서에만 있는 항목은 iPhone, iPad, Mac 인쇄에 꼭 필요한 경우에만 사용합니다.

DNS-SD TXT 레코드는 다음 공개 표준을 근거로 합니다.

| 항목 | 근거 |
|---|---|
| TXT 레코드 형식, `txtvers` | [RFC 6763](rfc6763.txt) 6절 |
| `rp`, `ty`, `note`, `adminurl`, `pdl`, `UUID`, `Color`, `Duplex`, `Copies`, `PaperMax` | [PWG 5100.14](pwg5100.14-ipp-everywhere.pdf) 표 3 |

공개 표준에 근거가 없지만 AirPrint 기기가 프린터를 찾는 데 쓰므로 남겨 둔 항목은
`_universal` 하위 유형, `URF` 키, `urf-supported` 속성, `image/urf` 형식입니다.
