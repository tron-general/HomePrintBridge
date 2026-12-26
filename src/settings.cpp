// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/**********************************************************************
 파일: src/settings.cpp
 기능: 프린터별 설정을 검사하고 파일(printers.ini)에 저장하거나 읽는다.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
**********************************************************************/
#include "settings.h"

#include "common.h"

#include <algorithm>
#include <fstream>
#include <sstream>

/*************************************************************************************
 알려도 되는 용지 종류 이름인지 확인한다. 이름은 PWG 5101.1에 등록된 것 중에서 골랐다.
 @param type media-type 값 (예: photographic-glossy)
 @return 목록에 있으면 true
*************************************************************************************/
bool KnownMediaType(const std::string& type) {
    static const char* const all[] = {
        "stationery", "stationery-inkjet", "stationery-heavyweight", "stationery-lightweight", "stationery-recycled", "stationery-bond",
        "stationery-cotton", "stationery-prepunched", "stationery-preprinted", "stationery-letterhead", "cardstock", "envelope", "labels",
        "transparency", "photographic", "photographic-glossy", "photographic-high-gloss", "photographic-semi-gloss", "photographic-satin",
        "photographic-matte"};
    return std::any_of(std::begin(all), std::end(all), [&](auto* x) { return type == x; });
}
/******************************
 공백으로 구분한 낱말을 나눈다.
 @param text 원본 문자열
 @return 낱말 목록
******************************/
std::vector<std::string> Words(const std::string& text) {
    std::vector<std::string> r; std::stringstream ss(text); std::string x;
    while (ss >> x) r.push_back(x);
    return r;
}

/**********************************************************************
 설정을 "이름=값" 줄로 바꾼다. 파일에 저장하거나 트레이에 보낼 때 쓴다.
 @return 항목마다 줄바꿈으로 끝나는 문자열
**********************************************************************/
std::string PrinterSettings::Text() const {
    auto join = [](const std::vector<std::string>& v) { std::string s; for (auto& x : v) s += (s.empty() ? "" : " ") + x; return s; };
    std::string q; for (int x : qualities) q += (q.empty() ? "" : " ") + std::to_string(x);
    return "kind=" + kind + "\nsizes=" + join(sizes) + "\nsize=" + size + "\ntypes=" + join(types) + "\ntype=" + type + "\nqualities=" + q +
           "\nquality=" + std::to_string(quality) + "\nhires=" + (hires ? "1" : "0") + "\ncolor=" + (color ? "1" : "0") + "\nduplex=" + (duplex ? "1" : "0") + "\n";
}
/*******************************************************************************************
 항목 하나의 값을 검사해서 넣는다. 다른 프로그램이 보낸 값일 수 있으므로 정해진 값만 받는다.
 @param key 항목 이름 (Text()가 쓰는 이름)
 @param value 값
 @return 넣었으면 true. 모르는 항목이거나 값이 잘못되었으면 false이고 바뀌지 않는다
*******************************************************************************************/
bool PrinterSettings::Set(const std::string& key, const std::string& value) {
    auto size1 = [](const std::string& s) { return !s.empty() && s.size() <= 80 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") == s.npos; };
    auto flag = [&](bool& b) { if (value != "0" && value != "1") return false; b = value == "1"; return true; };
    const std::vector<std::string> w = Words(value);
    if (key == "kind") { if (value != "document" && value != "photo" && value != "both") return false; kind = value; }
    else if (key == "sizes") { if (w.empty() || w.size() > 200 || !std::all_of(w.begin(), w.end(), size1)) return false; sizes = w; }
    else if (key == "size") { if (!size1(value)) return false; size = value; }
    else if (key == "types") { if (w.empty() || w.size() > 32 || !std::all_of(w.begin(), w.end(), KnownMediaType)) return false; types = w; }
    else if (key == "type") { if (!KnownMediaType(value)) return false; type = value; }
    else if (key == "qualities") {
        std::vector<int> q;
        for (auto& x : w) { if (x != "3" && x != "4" && x != "5") return false; q.push_back(x[0] - '0'); }
        if (q.empty() || !std::is_sorted(q.begin(), q.end()) || std::adjacent_find(q.begin(), q.end()) != q.end()) return false;
        qualities = q;
    }
    else if (key == "quality") { if (value != "3" && value != "4" && value != "5") return false; quality = value[0] - '0'; }
    else if (key == "hires") return flag(hires);
    else if (key == "color") return flag(color);
    else if (key == "duplex") return flag(duplex);
    else return false;
    return true;
}
/************************************************************************
 프린터가 지원하지 않는 용지 크기를 빼고, 기본값이 목록 안에 있게 맞춘다.
 @param supported 프린터가 지원하는 용지 크기 이름
 @param defaultSize 고른 크기가 없을 때 쓸 용지 크기 이름
 @return 없음
************************************************************************/
void PrinterSettings::Fit(const std::vector<std::string>& supported, const std::string& defaultSize) {
    auto has = [](const auto& v, const auto& x) { return std::find(v.begin(), v.end(), x) != v.end(); };
    auto unique = [](std::vector<std::string>& v) {
        std::vector<std::string> r; for (auto& x : v) if (std::find(r.begin(), r.end(), x) == r.end()) r.push_back(x);
        v = r;
    };
    std::erase_if(sizes, [&](auto& x) { return !has(supported, x); });
    if (sizes.empty()) sizes = {defaultSize};
    unique(sizes); unique(types);
    if (!has(sizes, size)) size = sizes[0];
    if (!has(types, type)) type = types[0];
    if (!has(qualities, quality)) quality = has(qualities, 4) ? 4 : qualities[0];
}

/*********************************************************
 저장된 설정을 읽는다. 잘못된 항목은 기본값으로 둔다.
 @param file printers.ini 경로
 @return Windows 프린터 이름별 설정. 파일이 없으면 빈 목록
*********************************************************/
std::map<std::string, PrinterSettings> LoadPrinterSettings(const std::wstring& file) {
    std::map<std::string, PrinterSettings> all; PrinterSettings* cur = nullptr;
    std::ifstream f(file.c_str(), std::ios::binary);
    for (std::string l; std::getline(f, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        const size_t e = l.find('=');
        if (e == l.npos || l[0] == '#') continue;
        const std::string k = l.substr(0, e), v = l.substr(e + 1);
        if (k == "printer") { cur = &all[v]; cur->custom = true; }
        else if (cur) cur->Set(k, v);
    }
    return all;
}
/********************************************************************************
 설정을 저장한다. 쓰는 도중에 꺼져도 원래 파일이 남도록 임시 파일에 쓴 뒤 바꾼다.
 @param file printers.ini 경로
 @param all Windows 프린터 이름별 설정
 @return 저장했으면 true
********************************************************************************/
bool SavePrinterSettings(const std::wstring& file, const std::map<std::string, PrinterSettings>& all) {
    std::string s = "# 트레이의 프린터 설정 창에서 저장한 값입니다. 서비스가 실행 중일 때 직접 고치면 덮어쓸 수 있습니다.\n";
    for (auto& [name, p] : all) s += "\nprinter=" + name + "\n" + p.Text();
    const std::wstring t = file + L".tmp";
    HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0; const bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr) && n == s.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok && MoveFileExW(t.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}
