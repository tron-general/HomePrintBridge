// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*****************************************************
 파일: src/ipp.cpp
 기능: IPP 메시지를 해석하고 응답을 만든다 (RFC 8010).
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
*****************************************************/
#include "common.h"
#include "ipp.h"

namespace ipp {
/*************************************
 16비트 정수를 빅 엔디언으로 덧붙인다.
 @param s 덧붙일 버퍼
 @param v 값. 하위 16비트만 쓴다
 @return 없음
*************************************/
static void P16(std::string& s, unsigned v) { s += (char)(v >> 8); s += (char)v; }
/*****************************************
 32비트 정수를 빅 엔디언 4바이트로 바꾼다.
 @param v 값
 @return 4바이트 문자열
*****************************************/
static std::string B32(uint32_t v) {
    return {(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v};
}

/**********************************************************************************
 요청의 속성 영역을 읽는다. 읽은 양이 budget을 넘으면 실패한다. Parse()에서만 쓴다.
**********************************************************************************/
struct Parser {
    const ReadFn& rd;
    size_t budget = 256 * 1024;   // 속성 영역 최대 크기
    /*******************************************************************
     정확히 n바이트를 읽는다.
     @param p 받을 버퍼
     @param n 읽을 바이트 수
     @return 성공하면 true. 데이터가 모자라거나 최대 크기를 넘으면 false
    *******************************************************************/
    bool Bytes(void* p, size_t n) {
        if (n > budget) return false;
        budget -= n;
        return n == 0 || rd(p, n);
    }
    /****************************************
     2바이트 길이와 그만큼의 데이터를 읽는다.
     @param s 읽은 데이터를 받는다
     @return 성공하면 true
    ****************************************/
    bool Lv(std::string& s) {
        uint8_t l[2];
        if (!Bytes(l, 2)) return false;
        s.resize(l[0] << 8 | l[1]);
        return Bytes(s.data(), s.size());
    }
    /*****************************************************************************************
     컬렉션의 구성원을 EndCollection까지 읽는다. BegCollection 값을 읽은 바로 다음에 호출한다.
     @param out 읽은 구성원을 덧붙인다
     @param depth 중첩 단계. 처음에는 0이고 6을 넘으면 거부한다
     @return 성공하면 true. 형식이 잘못되었으면 false
    *****************************************************************************************/
    bool Collection(std::vector<Attr>& out, int depth) {
        if (depth > 6) return false;
        for (;;) {
            uint8_t tag; std::string name; Value v;
            if (!Bytes(&tag, 1) || !Lv(name) || !Lv(v.data)) return false;
            if (tag == EndCollection) return true;
            if (tag == MemberName) { out.push_back({v.data, {}}); continue; }
            v.tag = tag;
            if (tag == BegCollection && !Collection(v.members, depth + 1)) return false;
            if (out.empty()) return false;
            out.back().values.push_back(std::move(v));
        }
    }
};

/**********************************************************************************
 IPP 요청의 머리글과 속성을 읽는다. 문서 데이터는 읽지 않으므로 이어서 읽으면 된다.
 @param rd 데이터를 읽는 함수. 정확히 n바이트를 읽지 못하면 false를 돌려줘야 한다
 @param r 결과를 받는다. 새로 만든 객체를 넘긴다
 @return 성공하면 true. 형식이 잘못되었거나 너무 크면 false
**********************************************************************************/
bool Parse(const ReadFn& rd, Request& r) {
    Parser p{rd};
    uint8_t h[8];
    if (!p.Bytes(h, 8)) return false;
    r.major = h[0]; r.minor = h[1];
    r.op = (uint16_t)(h[2] << 8 | h[3]);
    r.id = (uint32_t)h[4] << 24 | h[5] << 16 | h[6] << 8 | h[7];
    for (;;) {
        uint8_t tag;
        if (!p.Bytes(&tag, 1)) return false;
        if (tag == EndOfAttributes) return true;
        if (tag < 0x10) { r.groups.push_back({tag, {}}); continue; }
        std::string name; Value v; v.tag = tag;
        if (!p.Lv(name) || !p.Lv(v.data)) return false;
        if (tag == BegCollection && !p.Collection(v.members, 0)) return false;
        if (r.groups.empty()) return false;
        auto& at = r.groups.back().attrs;
        if (!name.empty()) at.push_back({name, {}});
        if (at.empty()) return false;
        at.back().values.push_back(std::move(v));
    }
}

/************************************************************************************
 이름으로 속성을 찾는다.
 @param a 찾을 목록
 @param name 속성 이름 (대소문자 구별)
 @return 값이 하나 이상인 속성의 포인터. 없으면 nullptr. a가 바뀌기 전까지만 유효하다
************************************************************************************/
const Attr* Find(const Attrs& a, const char* name) {
    for (auto& x : a) if (x.name == name && !x.values.empty()) return &x;
    return nullptr;
}
/***********************************************
 모든 그룹에서 속성을 찾는다.
 @param name 속성 이름
 @return 처음 찾은 속성의 포인터. 없으면 nullptr
***********************************************/
const Attr* Request::Find(const char* name) const {
    for (auto& g : groups) if (auto* a = ipp::Find(g.attrs, name)) return a;
    return nullptr;
}
/*****************************************************************
 문자열 속성의 첫 값을 구한다. 언어가 붙은 문자열이면 언어는 뺀다.
 @param name 속성 이름
 @param def 속성이 없거나 문자열이 아닐 때의 값
 @return 값 또는 def
*****************************************************************/
std::string Request::Str(const char* name, const std::string& def) const {
    auto* a = Find(name);
    if (!a) return def;
    const Value& v = a->values[0];
    if ((v.tag == 0x35 || v.tag == 0x36) && v.data.size() >= 4) {   // *WithLanguage: 언어 + 문자열
        size_t l = (uint8_t)v.data[0] << 8 | (uint8_t)v.data[1];
        return l + 4 <= v.data.size() ? v.data.substr(l + 4) : def;
    }
    return v.tag >= 0x40 ? v.data : def;
}
/******************************************
 integer, enum, boolean 값을 정수로 바꾼다.
 @param v 바꿀 값
 @param def 길이가 맞지 않을 때의 값
 @return 정수. boolean이면 0 또는 1
******************************************/
int ToInt(const Value& v, int def) {
    if (v.data.size() == 1) return v.data[0] != 0;
    if (v.data.size() != 4) return def;
    auto* p = (const uint8_t*)v.data.data();
    return (int)((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
}
/*************************************************
 정수 속성의 첫 값을 구한다.
 @param name 속성 이름
 @param def 속성이 없거나 형식이 맞지 않을 때의 값
 @return 값 또는 def
*************************************************/
int Request::Int(const char* name, int def) const {
    auto* a = Find(name);
    return a ? ToInt(a->values[0], def) : def;
}

/******************************************
 문자열 속성을 만든다.
 @param tag 값의 종류 (예: Text, Name, Uri)
 @param name 속성 이름
 @param v 값 목록
 @return 만든 속성
******************************************/
Attr Str(uint8_t tag, const char* name, const std::vector<std::string>& v) {
    Attr a{name, {}};
    for (auto& s : v) a.values.push_back({tag, s, {}});
    return a;
}
/**********************
 keyword 속성을 만든다.
 @param name 속성 이름
 @param v 키워드 목록
 @return 만든 속성
**********************/
Attr Kw(const char* name, const std::vector<std::string>& v) { return Str(Keyword, name, v); }
/******************************************************
 정수 속성을 만든다.
 @param name 속성 이름
 @param v 값 목록
 @param tag 값의 종류. 기본은 Integer이고 enum이면 Enum
 @return 만든 속성
******************************************************/
Attr Int(const char* name, const std::vector<int>& v, uint8_t tag) {
    Attr a{name, {}};
    for (int i : v) a.values.push_back({tag, B32(i), {}});
    return a;
}
/**********************
 boolean 속성을 만든다.
 @param name 속성 이름
 @param v 값
 @return 만든 속성
**********************/
Attr Bool(const char* name, bool v) { return {name, {{Boolean, std::string(1, (char)v), {}}}}; }
/*****************************
 rangeOfInteger 속성을 만든다.
 @param name 속성 이름
 @param lo 최솟값
 @param hi 최댓값
 @return 만든 속성
*****************************/
Attr RangeOf(const char* name, int lo, int hi) { return {name, {{Range, B32(lo) + B32(hi), {}}}}; }
/********************************************
 가로와 세로가 같은 resolution 속성을 만든다.
 @param name 속성 이름
 @param dpi 인치당 도트 수 목록
 @return 만든 속성
********************************************/
Attr Res(const char* name, const std::vector<int>& dpi) {
    Attr a{name, {}};
    for (int d : dpi) a.values.push_back({Resolution, B32(d) + B32(d) + '\3', {}});
    return a;
}
/****************************************************
 현재 시각(UTC)을 값으로 하는 dateTime 속성을 만든다.
 @param name 속성 이름
 @return 만든 속성
****************************************************/
Attr Date(const char* name) {
    SYSTEMTIME t; GetSystemTime(&t);
    std::string s; P16(s, t.wYear);
    for (int x : {(int)t.wMonth, (int)t.wDay, (int)t.wHour, (int)t.wMinute, (int)t.wSecond, 0, (int)'+', 0, 0})
        s += (char)x;
    return {name, {{DateTime, s, {}}}};
}
/**********************************************************
 값이 없음을 나타내는 속성을 만든다.
 @param name 속성 이름
 @param tag 이유. NoValue(값 없음) 또는 Unknown(알 수 없음)
 @return 만든 속성
**********************************************************/
Attr None(const char* name, uint8_t tag) { return {name, {{tag, "", {}}}}; }
/*************************************************
 컬렉션 속성을 만든다.
 @param name 속성 이름
 @param v 컬렉션 목록. 각 항목은 구성원 속성들이다
 @return 만든 속성
*************************************************/
Attr Col(const char* name, const std::vector<Attrs>& v) {
    Attr a{name, {}};
    for (auto& m : v) a.values.push_back({BegCollection, "", m});
    return a;
}

/*************************************************************
 값 하나를 전송 형식으로 덧붙인다. 컬렉션이면 구성원까지 쓴다.
 @param o 덧붙일 버퍼
 @param name 속성 이름. 같은 속성의 두 번째 값부터는 빈 문자열
 @param v 쓸 값
 @return 없음
*************************************************************/
static void PutValue(std::string& o, const std::string& name, const Value& v) {
    o += (char)v.tag; P16(o, (unsigned)name.size()); o += name;
    P16(o, (unsigned)v.data.size()); o += v.data;
    if (v.tag != BegCollection) return;
    for (auto& m : v.members) {
        PutValue(o, "", {MemberName, m.name, {}});
        for (auto& x : m.values) PutValue(o, "", x);
    }
    PutValue(o, "", {EndCollection, "", {}});
}

/***********************************************************
 IPP 응답을 만든다. 문자 집합과 언어 속성은 자동으로 넣는다.
 @param rq 응답할 요청. 버전과 요청 번호를 맞추는 데 쓴다
 @param status IPP 상태 코드 (0이면 성공)
 @param groups 보낼 속성 그룹
 @return HTTP 본문으로 보낼 바이트
***********************************************************/
std::string Encode(const Request& rq, uint16_t status, const std::vector<Group>& groups) {
    std::string o;
    o += (char)(rq.major == 1 ? 1 : 2); o += (char)(rq.major == 1 ? 1 : 0);
    P16(o, status); o += B32(rq.id);
    o += (char)OperationGroup;
    PutValue(o, "attributes-charset", {Charset, "utf-8", {}});
    PutValue(o, "attributes-natural-language", {Language, "en", {}});
    for (auto& g : groups) {
        o += (char)g.tag;
        for (auto& a : g.attrs)
            for (size_t i = 0; i < a.values.size(); ++i) PutValue(o, i ? "" : a.name, a.values[i]);
    }
    o += (char)EndOfAttributes;
    return o;
}
}
