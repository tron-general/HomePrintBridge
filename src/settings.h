// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/****************************************************************
 파일: src/settings.h
 기능: 프린터별 설정(일반/포토, 용지, 품질)의 자료형과 함수 선언.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
****************************************************************/
#pragma once
#include <map>
#include <string>
#include <vector>

/*********************************************************************************
 프린터 하나의 설정. 휴대폰에 알리는 IPP 필드의 값을 정한다.
 사용법: 트레이에서 받은 값은 Set()으로 넣고, 쓰기 전에 Fit()으로 프린터에 맞춘다.
*********************************************************************************/
struct PrinterSettings {
    bool custom = false;                            // false면 사용자가 정한 적이 없는 기본값
    std::string kind = "both";                      // document(일반), photo(포토), both(겸용) -> printer-kind
    std::vector<std::string> sizes;                 // 들어 있는 용지 크기 -> media-ready
    std::string size;                               // 기본 용지 크기 -> media-default
    std::vector<std::string> types{"stationery"};   // 용지 종류 -> media-type-supported
    std::string type = "stationery";                // 기본 용지 종류
    std::vector<int> qualities{3, 4, 5};            // 3 초안, 4 보통, 5 고품질 -> print-quality-supported
    int quality = 4;                                // -> print-quality-default
    bool hires = false;                             // 600dpi도 알리고, 고품질은 600dpi로 그린다
    bool color = true, duplex = true;               // false면 프린터가 지원해도 휴대폰에 알리지 않는다

    bool operator==(const PrinterSettings&) const = default;
    std::string Text() const;
    bool Set(const std::string& key, const std::string& value);
    void Fit(const std::vector<std::string>& supported, const std::string& defaultSize);
};

bool KnownMediaType(const std::string& type);
std::vector<std::string> Words(const std::string& text);
std::map<std::string, PrinterSettings> LoadPrinterSettings(const std::wstring& file);
bool SavePrinterSettings(const std::wstring& file, const std::map<std::string, PrinterSettings>& all);
