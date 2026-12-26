// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*****************************************
 파일: src/ipp.h
 기능: IPP 메시지의 자료형과 함수 선언.
       IPP 메시지 인코딩/디코딩 (RFC 8010)
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
*****************************************/
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ipp {
/*******************************************************
 속성 그룹과 값의 종류를 나타내는 태그 (RFC 8010 3.5절).
*******************************************************/
enum Tag : uint8_t {
    OperationGroup = 1, JobGroup = 2, EndOfAttributes = 3, PrinterGroup = 4,
    UnsupportedGroup = 5, Unsupported = 0x10, Unknown = 0x12, NoValue = 0x13, Integer = 0x21, Boolean = 0x22, Enum = 0x23,
    DateTime = 0x31, Resolution = 0x32, Range = 0x33, BegCollection = 0x34, EndCollection = 0x37,
    Text = 0x41, Name = 0x42, Keyword = 0x44, Uri = 0x45, UriScheme = 0x46,
    Charset = 0x47, Language = 0x48, MimeType = 0x49, MemberName = 0x4A
};
struct Attr;
/************************************************************************************************
 속성 값 하나. data는 전송 형식 그대로의 바이트이고, members는 컬렉션(BegCollection)일 때만 쓴다.
************************************************************************************************/
struct Value { uint8_t tag = 0; std::string data; std::vector<Attr> members; };
/******************************************************************************
 이름과 하나 이상의 값을 가진 속성. Str(), Int() 등으로 만들고 Find()로 찾는다.
******************************************************************************/
struct Attr { std::string name; std::vector<Value> values; };
using Attrs = std::vector<Attr>;
/*************************************************************
 같은 종류의 속성 묶음. tag는 OperationGroup, JobGroup 등이다.
*************************************************************/
struct Group { uint8_t tag; Attrs attrs; };

/************************************************************************
 해석한 IPP 요청. Parse()로 채운 뒤 Find(), Str(), Int()로 속성을 읽는다.
************************************************************************/
struct Request {
    uint8_t major = 2, minor = 0;
    uint16_t op = 0;
    uint32_t id = 0;
    std::vector<Group> groups;
    const Attr* Find(const char* name) const;
    std::string Str(const char* name, const std::string& def = "") const;
    int Int(const char* name, int def) const;
};

using ReadFn = std::function<bool(void*, size_t)>;   // 정확히 n바이트를 읽지 못하면 false
bool Parse(const ReadFn& read, Request& out);

int  ToInt(const Value& v, int def = 0);
const Attr* Find(const Attrs& a, const char* name);

Attr Str(uint8_t tag, const char* name, const std::vector<std::string>& v);
Attr Kw(const char* name, const std::vector<std::string>& v);
Attr Int(const char* name, const std::vector<int>& v, uint8_t tag = Integer);
Attr Bool(const char* name, bool v);
Attr RangeOf(const char* name, int lo, int hi);
Attr Res(const char* name, const std::vector<int>& dpi);
Attr Date(const char* name);
Attr None(const char* name, uint8_t tag = NoValue);
Attr Col(const char* name, const std::vector<Attrs>& v);

std::string Encode(const Request& req, uint16_t status, const std::vector<Group>& groups);
}
