// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/**********************************************************************************************************
 파일: src/mdns.cpp
 기능: 휴대폰이 프린터를 자동으로 찾을 수 있게 네트워크에 알린다.
       RFC 6762 (mDNS), RFC 6763 (DNS-SD) 응답기.
       모든 상태는 g_thread 하나에서만 바꾼다. g_mx는 다른 스레드와 공유하는 서비스 목록과 이름만 보호한다.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
**********************************************************************************************************/
#include "common.h"
#include "mdns.h"
#include "product.h"

#include <iphlpapi.h>
#include <mswsock.h>

#include <algorithm>
#include <fstream>
#include <random>
#include <set>
#include <thread>

namespace {
using Labels = std::vector<std::string>;
using Ms = ULONGLONG;
enum : uint16_t { T_A = 1, T_PTR = 12, T_TXT = 16, T_SRV = 33, T_NSEC = 47, T_ANY = 255 };

const Labels kType{"_ipp", "_tcp", "local"};
const Labels kUniversal{"_universal", "_sub", "_ipp", "_tcp", "local"};   // AirPrint 필수 하위 유형
// IPP Everywhere용 하위 유형. 선언 보류: PWG 5100.14의 필수 항목을 모두 구현하고 확인한 뒤에만 다시 켤 것
// (기준: Docs/pwg5100.14-ipp-everywhere.pdf). 켤 때는 아래 kPrint가 주석 처리된 곳을 모두 되살리고,
// src/server.cpp의 ipp-features-supported("ipp-everywhere")도 반드시 함께 켜야 한다.
// const Labels kPrint{"_print", "_sub", "_ipp", "_tcp", "local"};
const Labels kEnum{"_services", "_dns-sd", "_udp", "local"};

/*****************************
 응답 지연에 쓸 난수를 구한다.
 @param lo 최솟값 (포함)
 @param hi 최댓값 (포함)
 @return lo 이상 hi 이하의 수
*****************************/
int Random(int lo, int hi) {
    static std::mt19937 g{std::random_device{}()};
    return std::uniform_int_distribution<int>(lo, hi)(g);
}
/******************************************************************
 이름을 압축하지 않은 DNS 전송 형식으로 바꾼다.
 @param n 점으로 나눈 이름의 각 부분. 63바이트가 넘는 부분은 잘린다
 @return 길이와 내용을 이어 붙이고 0으로 끝나는 바이트
******************************************************************/
std::string Wire(const Labels& n) {
    std::string r;
    for (auto& l : n) { r += (char)std::min<size_t>(l.size(), 63); r += l.substr(0, 63); }
    return r + '\0';
}
/*******************************************************
 대소문자를 가리지 않고 이름을 비교할 때 쓸 키를 만든다.
 @param n 이름
 @return 소문자로 바꾼 전송 형식
*******************************************************/
std::string NameKey(const Labels& n) { return Lower(Wire(n)); }
/*****************************************
 16비트 정수를 빅 엔디언 2바이트로 바꾼다.
 @param v 값
 @return 2바이트 문자열
*****************************************/
std::string B16(int v) { return {(char)(v >> 8), (char)v}; }

/****************************************************************************************************
 보낼 DNS 레코드 하나. unique면 이 PC만 쓰는 레코드라서 cache-flush 비트를 붙인다. ttl은 초 단위이다.
****************************************************************************************************/
struct Rec {
    Labels name; uint16_t type; bool unique; uint32_t ttl;
    std::string pre; Labels target; std::string post;       // rdata = pre + target(이름) + post
    /***********************************************************
     압축하지 않은 rdata를 만든다. 받은 레코드와 비교할 때 쓴다.
     @return rdata 바이트
    ***********************************************************/
    std::string Rdata() const { return pre + (target.empty() ? "" : Wire(target)) + post; }
    /***********************************
     같은 레코드인지 구별할 키를 만든다.
     @return 이름, 형식, rdata를 이은 값
    ***********************************/
    std::string Key() const { return NameKey(name) + B16(type) + Rdata(); }
};
using Recs = std::vector<Rec>;

/**************************************************************************************************************
 보낼 mDNS 패킷을 만든다. 사용법: Question()과 Add()로 채운 뒤 Finish()가 돌려준 바이트를 보낸다.
 질문, answer, authority, additional 순서로 넣어야 한다. legacy면 5353이 아닌 포트에서 온 질의에 맞춰 응답한다.
**************************************************************************************************************/
struct Packet {
    std::string b = std::string(12, '\0');
    std::vector<std::pair<Labels, int>> seen;
    int counts[4]{};
    bool legacy = false;
    /***********************
     16비트 정수를 덧붙인다.
     @param v 값
     @return 없음
    ***********************/
    void U16(int v) { b += B16(v); }
    /*********************************************************************
     이름을 덧붙인다.
     @param n 이름
     @param compress true면 앞에 나온 같은 이름을 가리키는 방식으로 줄인다
     @return 없음
    *********************************************************************/
    void Name(const Labels& n, bool compress = true) {
        if (!compress) { b += Wire(n); return; }
        for (size_t i = 0; i < n.size(); ++i) {
            Labels tail(n.begin() + i, n.end());
            for (auto& [l, off] : seen) if (l == tail) { U16(0xC000 | off); return; }
            if (b.size() < 0x3FFF) seen.push_back({tail, (int)b.size()});
            std::string lab = n[i].substr(0, 63);
            b += (char)lab.size(); b += lab;
        }
        b += '\0';
    }
    /************************************************************
     질문을 넣는다.
     @param n 이름
     @param type 레코드 형식 (T_PTR 등)
     @param cls 클래스. 유니캐스트 응답을 원하면 0x8001, 아니면 1
     @return 없음
    ************************************************************/
    void Question(const Labels& n, int type, int cls) { Name(n); U16(type); U16(cls); ++counts[0]; }
    /**************************************************************
     레코드를 넣는다.
     sec: 1=answer 2=authority 3=additional
     @param sec 넣을 영역
     @param r 레코드
     @param bye true면 TTL을 0으로 보내 사라졌음을 알린다 (goodbye)
     @return 없음
    **************************************************************/
    void Add(int sec, const Rec& r, bool bye = false) {
        uint32_t ttl = bye ? 0 : legacy ? std::min<uint32_t>(r.ttl, 10) : r.ttl;
        Name(r.name); U16(r.type); U16(r.unique && !legacy && sec != 2 ? 0x8001 : 1);
        U16((int)(ttl >> 16)); U16((int)(ttl & 0xFFFF));
        size_t at = b.size(); U16(0);
        b += r.pre;
        if (!r.target.empty()) Name(r.target, !(legacy && r.type == T_SRV));   // legacy 응답의 SRV는 압축 금지 (18.14절)
        b += r.post;
        size_t len = b.size() - at - 2;
        b[at] = (char)(len >> 8); b[at + 1] = (char)len;
        ++counts[sec];
    }
    /****************************************************
     머리글을 채워 패킷을 완성한다.
     @param response true면 응답, false면 질의
     @param id 질의 번호. legacy 응답에만 쓰고 나머지는 0
     @return 보낼 바이트
    ****************************************************/
    std::string Finish(bool response, uint16_t id = 0) {
        std::string h = B16(id) + B16(response ? 0x8400 : 0);
        for (int c : counts) h += B16(c);
        return h + b.substr(12);
    }
};

// ------------------------------------------------------------ 수신 패킷 해석
/************************************************************************
 받은 패킷의 질문 하나. cls의 최상위 비트는 유니캐스트 응답 요청(QU)이다.
************************************************************************/
struct Question { Labels name; int type; int cls; };
/***************************************************************************************************
 받은 패킷의 레코드 하나. rdata의 이름은 압축을 푼 상태이고, sec는 1=answer 2=authority 3=additional
***************************************************************************************************/
struct InRec { Labels name; int type, cls; uint32_t ttl; std::string rdata; int sec; };
/************************************
 해석한 패킷 하나. Decode()로 채운다.
************************************/
struct Message { int id = 0, flags = 0; std::vector<Question> qs; std::vector<InRec> recs; };

/******************************************************************************************************
 받은 패킷을 앞에서부터 읽는다. 범위를 벗어나거나 형식이 잘못되면 ok가 false가 되므로 읽은 뒤 확인한다.
******************************************************************************************************/
struct Reader {
    const uint8_t* d; size_t n; size_t o = 0; bool ok = true;
    /**********************************************************
     16비트 정수를 읽고 다음으로 넘어간다.
     @return 값. 남은 데이터가 모자라면 0이고 ok가 false가 된다
    **********************************************************/
    int U16() { if (o + 2 > n) { ok = false; return 0; } int v = d[o] << 8 | d[o + 1]; o += 2; return v; }
    /************************************************************
     이름을 압축을 풀어 읽고 다음으로 넘어간다.
     @return 이름. 잘못되었으면 읽은 데까지이고 ok가 false가 된다
    ************************************************************/
    Labels Name() {
        Labels r; size_t p = o; bool jumped = false; int hops = 0;
        for (;;) {
            if (p >= n) { ok = false; return r; }
            uint8_t l = d[p];
            if ((l & 0xC0) == 0xC0) {
                if (p + 2 > n || ++hops > 16) { ok = false; return r; }
                if (!jumped) o = p + 2;
                jumped = true;
                p = (l & 0x3F) << 8 | d[p + 1];
                continue;
            }
            if (l & 0xC0 || p + 1 + l > n || r.size() > 64) { ok = false; return r; }
            ++p;
            if (!l) { if (!jumped) o = p; return r; }
            r.emplace_back((const char*)d + p, l);
            p += l;
        }
    }
};

/************************************************
 받은 패킷을 해석한다.
 @param d 패킷 데이터
 @param n 바이트 수
 @param m 결과를 받는다. 새로 만든 객체를 넘긴다
 @return 성공하면 true. 형식이 잘못되었으면 false
************************************************/
bool Decode(const uint8_t* d, size_t n, Message& m) {
    Reader r{d, n};
    m.id = r.U16(); m.flags = r.U16();
    int c[4]; for (int& x : c) x = r.U16();
    if (!r.ok || c[0] > 256) return false;
    for (int k = 0; k < c[0]; ++k) {
        Question q; q.name = r.Name(); q.type = r.U16(); q.cls = r.U16();
        if (!r.ok) return false;
        m.qs.push_back(q);
    }
    for (int sec = 1; sec < 4; ++sec)
        for (int k = 0; k < c[sec]; ++k) {
            InRec x; x.sec = sec; x.name = r.Name(); x.type = r.U16(); x.cls = r.U16() & 0x7FFF;
            x.ttl = (uint32_t)r.U16() << 16; x.ttl |= (uint32_t)r.U16();
            size_t len = (size_t)r.U16(), end = r.o + len;
            if (!r.ok || end > n) return false;
            // 이름이 든 rdata는 압축을 풀어서 비교한다 (8.2절)
            if (x.type == T_SRV && len >= 7) { x.rdata.assign((const char*)d + r.o, 6); r.o += 6; x.rdata += Wire(r.Name()); }
            else if (x.type == T_PTR || x.type == T_NSEC) {
                x.rdata = Wire(r.Name());
                if (r.ok && r.o < end) x.rdata.append((const char*)d + r.o, end - r.o);
            } else x.rdata.assign((const char*)d + r.o, len);
            if (!r.ok) return false;
            r.o = end;
            m.recs.push_back(std::move(x));
        }
    return true;
}

// ------------------------------------------------------------ 이름과 레코드
std::mutex g_mx;
std::vector<MdnsService> g_services;
bool g_on = true;
std::map<std::string, int> g_suffix;        // 원래 이름 -> 충돌로 붙인 번호 (파일에 저장)
std::wstring g_file;
std::string g_only;
std::thread g_thread;

/*************************************************************************************************
 이 서비스가 쓸 호스트 이름의 기본값을 만든다. PC 이름에 해시를 붙여 다른 장치와 겹치지 않게 한다.
 @return ".local"을 뺀 이름. 다시 호출해도 같다
*************************************************************************************************/
std::string HostBase() {
    static const std::string h = [] {
        std::string r = PRODUCT_HOST;
        for (char c : Lower(HostName())) r += (unsigned char)c < 128 && isalnum((unsigned char)c) ? c : '-';
        if (r.size() > 50) r.resize(50);
        char x[8]; snprintf(x, sizeof x, "-%04x", (unsigned)(Fnv64(HostName()) & 0xFFFF));
        return r + x;
    }();
    return h;
}
const char* const kHostId = "\1host";
/***************************************************
 충돌로 붙은 번호를 반영한 실제 이름을 구한다.
 g_mx를 잡은 상태에서 호출
 @param id 원래 서비스 이름. 호스트 이름이면 kHostId
 @return 실제로 광고하는 이름 (63바이트 이하)
***************************************************/
std::string ActualName(const std::string& id) {
    auto it = g_suffix.find(id);
    int n = it == g_suffix.end() ? 1 : it->second;
    if (id == kHostId) return n > 1 ? HostBase() + "-" + std::to_string(n) : HostBase();
    if (n <= 1) return id;
    std::string s = " (" + std::to_string(n) + ")", b = id;
    size_t max = 63 - s.size();
    if (b.size() > max) { while (max && ((unsigned char)b[max] & 0xC0) == 0x80) --max; b.resize(max); }
    return b + s;
}

/************************************************************************************
 이 PC가 단독으로 소유하려는 이름 하나와 그 레코드. id는 번호를 붙이기 전의 이름이다.
************************************************************************************/
struct Own {                // 이 PC가 단독으로 소유하려는 이름 하나
    std::string id; Labels name; bool host = false;
    Recs unique, shared;    // unique: probing 대상, shared: PTR
    /**************************************
     이 이름과 관련된 모든 레코드를 구한다.
     @return shared와 unique를 합친 목록
    **************************************/
    Recs All() const { Recs r = shared; r.insert(r.end(), unique.begin(), unique.end()); return r; }
};

/*****************************************************************************************************************
 이름 하나의 진행 상태. probes와 announces는 보낸 횟수, ready는 사용해도 되는 상태, next는 다음에 처리할 시각이다.
*****************************************************************************************************************/
struct NameState {
    int probes = 0, announces = 0; bool ready = false; Ms next = 0;
    std::string sig; Recs last;     // 마지막으로 광고한 내용 (goodbye용)
};
/************************************************
 네트워크 어댑터 하나의 소켓, 주소와 이름별 상태.
************************************************/
struct Iface {
    SOCKET s; std::string key; std::vector<in_addr> addrs; std::vector<int> prefix;    // prefix: 서브넷 길이
    std::map<std::string, NameState> names;     // NameKey -> 상태
    std::map<std::string, Ms> sent;             // 레코드 -> 마지막 멀티캐스트 시각
};
/**********************************************************************************************
 잠시 뒤에 답할 질의. due가 되면 Answer()로 처리한다. known은 질의한 쪽이 이미 아는 레코드이다.
**********************************************************************************************/
struct Pending {
    std::string iface; sockaddr_in from; int id; bool legacy, probe; Ms due;
    std::vector<Question> qs; std::vector<InRec> known;
};
std::vector<Iface> g_if;
std::vector<Pending> g_pending;
std::vector<std::pair<uint64_t, Ms>> g_mine;    // 최근에 보낸 패킷 (되돌아온 자기 패킷 구별용)
std::vector<Ms> g_conflicts;

/****************************************************************************************
 이 네트워크에서 광고할 이름과 레코드를 만든다.
 @param i 네트워크 어댑터. A 레코드에 이 어댑터의 주소를 쓴다
 @return 호스트 이름이 첫 번째이고 프린터가 뒤따른다. 꺼져 있거나 프린터가 없으면 빈 목록
****************************************************************************************/
std::vector<Own> Owned(const Iface& i) {
    std::lock_guard lk(g_mx);
    std::vector<Own> r;
    if (!g_on || g_services.empty()) return r;
    const std::string host = ActualName(kHostId);
    const Labels hl{host, "local"};
    Own h; h.id = kHostId; h.name = hl; h.host = true;
    for (auto& a : i.addrs) h.unique.push_back({hl, T_A, true, 120, std::string((const char*)&a, 4), {}, ""});
    r.push_back(h);
    for (auto& s : g_services) {
        Own o; o.id = s.instance; o.name = {ActualName(s.instance), "_ipp", "_tcp", "local"};
        o.unique.push_back({o.name, T_SRV, true, 120, std::string(4, '\0') + B16(s.port), hl, ""});
        std::string t;
        for (std::string x : s.txt) {
            if (size_t p = x.find("{host}"); p != x.npos) x.replace(p, 6, host);
            x = x.substr(0, 255);
            t += (char)x.size(); t += x;
        }
        o.unique.push_back({o.name, T_TXT, true, 4500, t, {}, ""});
        for (auto* p : {&kType, &kUniversal /*, &kPrint */}) o.shared.push_back({*p, T_PTR, false, 4500, "", o.name, ""});
        o.shared.push_back({kEnum, T_PTR, false, 4500, "", kType, ""});
        r.push_back(o);
    }
    return r;
}
/**************************************************************************
 호스트 이름의 NSEC 레코드를 만든다.
 "이 이름에는 A 레코드만 있음" -> 클라이언트가 AAAA 응답을 기다리지 않게 함
 @param host 호스트 이름
 @return 만든 레코드
**************************************************************************/
Rec Nsec(const Labels& host) { return {host, T_NSEC, true, 120, "", host, std::string("\0\1\x40", 3)}; }
/************************************************
 서비스 이름의 NSEC 레코드를 만든다.
 서비스 이름에는 TXT(16)와 SRV(33)만 있음 (6.1절)
 @param n 서비스 이름
 @return 만든 레코드
************************************************/
Rec NsecService(const Labels& n) { return {n, T_NSEC, true, 4500, "", n, std::string("\0\5\0\0\x80\0\x40", 7)}; }

// ------------------------------------------------------------ 송신
/****************************************************************************
 패킷을 보낸다. 멀티캐스트한 패킷은 되돌아왔을 때 구별할 수 있게 기억해 둔다.
 @param i 보낼 네트워크 어댑터
 @param d 패킷 데이터
 @param to 받을 주소. nullptr이면 224.0.0.251:5353으로 멀티캐스트
 @return 없음
****************************************************************************/
void Send(const Iface& i, const std::string& d, const sockaddr_in* to = nullptr) {
    sockaddr_in m{}; m.sin_family = AF_INET; m.sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &m.sin_addr);
    if (!to) {
        to = &m;
        Ms now = GetTickCount64();
        std::erase_if(g_mine, [&](auto& x) { return now - x.second > 10000; });
        g_mine.push_back({Fnv64(d), now});
    }
    sendto(i.s, d.data(), (int)d.size(), 0, (const sockaddr*)to, sizeof *to);
}
/******************************************************
 이 레코드를 마지막으로 멀티캐스트한 시각을 구한다.
 @param i 네트워크 어댑터
 @param r 레코드
 @return GetTickCount64() 기준 시각. 보낸 적이 없으면 0
******************************************************/
Ms LastSent(const Iface& i, const Rec& r) { auto it = i.sent.find(r.Key()); return it == i.sent.end() ? 0 : it->second; }

/*****************************************************************************************************
 응답을 멀티캐스트하고 보낸 시각을 기록한다.
 같은 레코드를 minGap(ms) 안에 다시 멀티캐스트하지 않는다 (6절). 크기가 커지면 부가 레코드는 생략한다.
 @param i 보낼 네트워크 어댑터
 @param answers 응답 레코드. 최근에 보낸 것을 빼고 남은 것이 없으면 아무것도 보내지 않는다
 @param extras 함께 보내면 좋은 부가 레코드
 @param minGap 같은 레코드를 다시 보내기까지의 최소 간격(ms)
 @return 없음
*****************************************************************************************************/
void Multicast(Iface& i, Recs answers, Recs extras, Ms minGap) {
    Ms now = GetTickCount64();
    std::set<std::string> dup;
    auto drop = [&](const Rec& r) { Ms l = LastSent(i, r); return (l && now - l < minGap) || !dup.insert(r.Key()).second; };
    std::erase_if(answers, drop);
    if (answers.empty()) return;
    std::erase_if(extras, drop);
    if (i.sent.size() > 2000) std::erase_if(i.sent, [&](auto& x) { return now - x.second > 10000; });
    Packet p;
    for (auto& r : answers) { p.Add(1, r); i.sent[r.Key()] = now; }
    for (auto& r : extras) if (p.b.size() + r.Rdata().size() < 1300) { p.Add(3, r); i.sent[r.Key()] = now; }
    Send(i, p.Finish(true));
}
/*******************************************************************
 레코드가 사라졌음을 알린다. 상대의 목록에서 프린터가 바로 없어진다.
 @param i 보낼 네트워크 어댑터
 @param recs 사라진 레코드
 @return 없음
*******************************************************************/
void Goodbye(const Iface& i, const Recs& recs) {
    Packet p; bool any = false;
    for (auto& r : recs) if (r.name != kEnum) { p.Add(1, r, true); any = true; }
    if (any) Send(i, p.Finish(true));
}

// ------------------------------------------------------------ probing, 충돌 (8, 9절)
/*******************************************************************************
 충돌로 붙인 번호를 파일에 저장한다. 다시 시작해도 같은 이름을 쓰기 위한 것이다.
 @return 없음
*******************************************************************************/
void SaveNames() {      // g_mx를 잡은 상태에서 호출
    if (g_file.empty()) return;
    std::ofstream f(g_file.c_str(), std::ios::trunc | std::ios::binary);
    for (auto& [id, n] : g_suffix) f << n << '\t' << (id == kHostId ? "" : id) << '\n';
}
/**************************************************************************************************
 다른 장치가 쓰는 이름을 포기하고 다음 번호를 붙인다. 새 이름은 Tick()이 probing부터 다시 시작한다.
 @param o 충돌한 이름
 @return 없음
**************************************************************************************************/
void Rename(const Own& o) {
    std::string to;
    {
        std::lock_guard lk(g_mx);
        int& n = g_suffix[o.id];
        n = std::max(n, 1);
        for (bool clash = true; clash;) {
            ++n; to = ActualName(o.id); clash = false;
            for (auto& s : g_services) clash |= !o.host && s.instance != o.id && Lower(ActualName(s.instance)) == Lower(to);
        }
        SaveNames();
    }
    Log("mDNS: 이름 '%s'을(를) 다른 장치가 사용 중이라 '%s'(으)로 바꿉니다", o.name[0].c_str(), to.c_str());
    for (auto& i : g_if) i.names.erase(NameKey(o.name));     // 상대가 쓰는 이름이므로 goodbye를 보내지 않음
}
/*********************************************
 probing을 시작하기 전에 기다릴 시간을 구한다.
 @return 기다릴 시간(ms)
*********************************************/
Ms ProbeDelay() {       // 10초에 15번 이상 충돌하면 5초씩 기다린다
    Ms now = GetTickCount64();
    std::erase_if(g_conflicts, [&](Ms t) { return now - t > 10000; });
    return g_conflicts.size() >= 15 ? 5000 : Random(0, 250);
}

/*************************************************************************************************************
 이름마다 probing과 광고를 다음 단계로 진행하고, 없어진 이름은 goodbye를 보낸다. Loop()에서 반복해서 호출한다.
 @param i 처리할 네트워크 어댑터
 @return 없음
*************************************************************************************************************/
void Tick(Iface& i) {
    Ms now = GetTickCount64();
    auto owned = Owned(i);
    for (auto it = i.names.begin(); it != i.names.end();) {
        bool live = std::any_of(owned.begin(), owned.end(), [&](auto& o) { return NameKey(o.name) == it->first; });
        if (live) { ++it; continue; }
        if (it->second.ready) Goodbye(i, it->second.last);
        it = i.names.erase(it);
    }
    for (auto& o : owned) {
        auto [it, fresh] = i.names.try_emplace(NameKey(o.name));
        NameState& st = it->second;
        if (fresh) st.next = now + ProbeDelay();
        std::string sig; for (auto& r : o.All()) sig += r.Key();
        if (st.ready && sig != st.sig) { st.announces = 0; st.next = now; }     // 내용이 바뀌면 다시 광고
        st.sig = sig;
        if (now < st.next) continue;
        if (!st.ready) {
            if (st.probes < 3) {
                Packet p;
                p.Question(o.name, T_ANY, 0x8001);          // QU: 상대가 유니캐스트로 바로 답할 수 있게
                for (auto& r : o.unique) p.Add(2, r);       // 동시 probing 판정용 (8.2절)
                Send(i, p.Finish(false));
                ++st.probes; st.next = now + 250;
                continue;
            }
            st.ready = true; st.announces = 0;
        }
        if (st.announces >= 2) continue;
        Recs all = o.All(); Ms wait = 0;
        if (o.host) all.push_back(Nsec(o.name));
        for (auto& r : all) if (r.name != kEnum) if (Ms l = LastSent(i, r); l && now - l < 1000) wait = std::max(wait, l + 1000);
        if (wait) { st.next = wait; continue; }
        Multicast(i, all, {}, 1000);
        st.last = all; ++st.announces; st.next = now + 1100;
    }
}

/********************************************************************************************************
 다른 장치의 응답에서 이름 충돌을 찾아 처리한다. probing 중이면 이름을 바꾸고, 사용 중이면 다시 확인한다.
 @param i 받은 네트워크 어댑터
 @param m 받은 응답
 @return 없음
********************************************************************************************************/
void OnResponse(Iface& i, const Message& m) {
    for (auto& o : Owned(i)) {
        auto it = i.names.find(NameKey(o.name));
        if (it == i.names.end()) continue;
        NameState& st = it->second;
        if (!st.ready && !st.probes) continue;      // 첫 probe 이전의 응답은 무시 (8.1절)
        bool conflict = false;
        for (auto& r : m.recs) {
            if (!r.ttl || r.cls != 1 || NameKey(r.name) != it->first) continue;
            bool sameType = false, same = false;
            for (auto& x : o.unique) if (x.type == r.type) { sameType = true; same |= x.Rdata() == r.rdata; }
            if (o.host && r.type == T_A)            // 이 PC의 다른 네트워크 주소는 충돌이 아님
                for (auto& f : g_if) for (auto& a : f.addrs) same |= r.rdata == std::string((const char*)&a, 4);
            conflict |= st.ready ? sameType && !same : !same;
        }
        if (!conflict) continue;
        g_conflicts.push_back(GetTickCount64());
        if (!st.ready) { Rename(o); return; }
        Log("mDNS: '%s' 이름 충돌 감지, 다시 확인합니다", o.name[0].c_str());
        for (auto& f : g_if)
            if (auto k = f.names.find(NameKey(o.name)); k != f.names.end()) {
                k->second.ready = false; k->second.probes = 0; k->second.next = GetTickCount64() + ProbeDelay();
            }
    }
}

/********************************************************************************************
 동시에 같은 이름을 probing하는 장치가 있으면 우선순위를 정한다. 지면 1초 뒤에 다시 시도한다.
 다른 장치가 같은 이름을 동시에 probing: 사전순으로 뒤인 쪽이 이긴다 (8.2절)
 @param i 받은 네트워크 어댑터
 @param m 받은 질의
 @return 없음
********************************************************************************************/
void Tiebreak(Iface& i, const Message& m) {
    for (auto& o : Owned(i)) {
        auto it = i.names.find(NameKey(o.name));
        if (it == i.names.end() || it->second.ready || !it->second.probes) continue;
        using K = std::pair<int, std::string>;
        auto less = [](const K& a, const K& b) {
            if (a.first != b.first) return a.first < b.first;
            return std::lexicographical_compare(a.second.begin(), a.second.end(), b.second.begin(), b.second.end(),
                                                [](char x, char y) { return (unsigned char)x < (unsigned char)y; });
        };
        std::vector<K> mine, theirs;
        for (auto& r : m.recs) if (r.sec == 2 && r.cls == 1 && NameKey(r.name) == it->first) theirs.push_back({r.type, r.rdata});
        if (theirs.empty()) continue;
        for (auto& r : o.unique) mine.push_back({r.type, r.Rdata()});
        std::sort(mine.begin(), mine.end(), less); std::sort(theirs.begin(), theirs.end(), less);
        if (std::lexicographical_compare(mine.begin(), mine.end(), theirs.begin(), theirs.end(), less)) {
            it->second.probes = 0; it->second.next = GetTickCount64() + 1000;
        }
    }
}

// ------------------------------------------------------------ 질의 응답
/*************************************************************************************************
 여러 장치가 함께 쓰는 이름(서비스 유형)인지 확인한다. 이런 이름에는 시간을 조금 두고 답해야 한다.
 @param n 이름
 @return 함께 쓰는 이름이면 true
*************************************************************************************************/
bool SharedName(const Labels& n) {
    std::string k = NameKey(n);
    return k == NameKey(kType) || k == NameKey(kUniversal) /* || k == NameKey(kPrint) */ || k == NameKey(kEnum);
}

/*************************************************************************************
 받은 질의를 g_pending에 넣어 정해진 시간 뒤에 답하게 한다. 64개가 밀려 있으면 버린다.
 @param i 받은 네트워크 어댑터
 @param m 받은 질의
 @param from 보낸 주소
 @return 없음
*************************************************************************************/
void OnQuery(Iface& i, const Message& m, const sockaddr_in& from) {
    Ms now = GetTickCount64();
    bool tc = m.flags & 0x0200;
    Tiebreak(i, m);
    // 앞서 TC로 미뤄 둔 질의에 이어지는 Known-Answer (7.2절)
    for (auto& p : g_pending) {
        if (p.iface != i.key || p.from.sin_addr.s_addr != from.sin_addr.s_addr || p.from.sin_port != from.sin_port || p.probe || !m.qs.empty()) continue;
        for (auto& r : m.recs) if (r.sec == 1 && p.known.size() < 2000) p.known.push_back(r);
        if (tc) p.due = now + Random(400, 500);
        return;
    }
    if (m.qs.empty() || g_pending.size() >= 64) return;
    Pending p{i.key, from, m.id, ntohs(from.sin_port) != 5353, false, now, m.qs, {}};
    bool shared = m.qs.size() > 1;
    for (auto& q : m.qs) shared |= SharedName(q.name);
    for (auto& r : m.recs) { if (r.sec == 1) p.known.push_back(r); if (r.sec == 2) p.probe = true; }
    if (!p.probe) p.due += tc ? Random(400, 500) : shared ? Random(20, 120) : 0;      // 6절. 이름 방어는 즉시
    g_pending.push_back(p);
}

/********************************************************************
 미뤄 둔 질의에 답한다. 상황에 따라 유니캐스트나 멀티캐스트로 보낸다.
 돌려주는 값: 0이면 처리 완료, 아니면 다시 시도할 시각
 @param i 질의를 받은 네트워크 어댑터
 @param p 답할 질의
********************************************************************/
Ms Answer(Iface& i, const Pending& p) {
    /*******************************************
     질문 하나에 대한 응답 레코드와 부가 레코드.
    *******************************************/
    struct Unit { Recs answers, extras; };
    std::vector<Unit> units;
    auto owned = Owned(i);
    std::erase_if(owned, [&](auto& o) { auto it = i.names.find(NameKey(o.name)); return it == i.names.end() || !it->second.ready; });
    if (owned.empty()) return 0;
    const Own* host = owned[0].host ? &owned[0] : nullptr;
    auto known = [&](const Rec& r) {
        return std::any_of(p.known.begin(), p.known.end(), [&](auto& k) {
            return k.type == r.type && k.ttl >= r.ttl / 2 && NameKey(k.name) == NameKey(r.name) && Lower(k.rdata) == Lower(r.Rdata());
        });
    };
    auto withHost = [&](Recs& x) { if (host) { for (auto& r : host->unique) x.push_back(r); x.push_back(Nsec(host->name)); } };

    bool unicast = !p.qs.empty();
    for (auto& q : p.qs) {
        int cls = q.cls & 0x7FFF;
        if (cls != 1 && cls != 255) continue;
        unicast &= p.legacy || (q.cls & 0x8000);
        std::string k = NameKey(q.name);
        for (auto& o : owned) {
            Unit u;
            if (q.type == T_PTR || q.type == T_ANY)
                for (auto& r : o.shared) if (NameKey(r.name) == k) {
                    u.answers.push_back(r);
                    if (r.name != kEnum) { u.extras = o.unique; withHost(u.extras); }
                }
            if (NameKey(o.name) == k) {
                for (auto& r : o.unique) if (q.type == r.type || q.type == T_ANY) u.answers.push_back(r);
                if (!o.host && u.answers.empty()) u.answers.push_back(NsecService(o.name));
                if (o.host) (u.answers.empty() ? u.answers : u.extras).push_back(Nsec(o.name));
                else if (q.type == T_SRV || q.type == T_ANY) withHost(u.extras);
            }
            std::erase_if(u.answers, known);
            if (!u.answers.empty()) units.push_back(u);
        }
    }
    if (units.empty()) return 0;

    Ms now = GetTickCount64();
    if (!p.legacy && !p.probe && unicast)       // 최근(TTL의 1/4)에 멀티캐스트하지 않았으면 멀티캐스트로 답한다 (5.4절)
        for (auto& u : units) for (auto& r : u.answers) { Ms l = LastSent(i, r); if (!l || now - l > r.ttl * 250ull) unicast = false; }
    if (unicast) {
        Packet out; out.legacy = p.legacy;
        if (p.legacy) for (auto& q : p.qs) out.Question(q.name, q.type, 1);
        std::set<std::string> dup;
        for (auto& u : units) for (auto& r : u.answers) if (dup.insert(r.Key()).second) out.Add(1, r);
        for (auto& u : units) for (auto& r : u.extras)
            if (out.b.size() + r.Rdata().size() < 1300 && dup.insert(r.Key()).second) out.Add(3, r);
        Send(i, out.Finish(true, p.legacy ? (uint16_t)p.id : 0), &p.from);
        return 0;
    }
    if (p.probe) {      // 이름 방어: 마지막 전송 후 250ms만 지나면 된다
        Ms wait = 0;
        for (auto& u : units) for (auto& r : u.answers) if (Ms l = LastSent(i, r); l && now - l < 250) wait = std::max(wait, l + 250);
        if (wait) return wait;
    }
    for (auto& u : units) Multicast(i, u.answers, u.extras, p.probe ? 250 : 1000);
    return 0;
}

// ------------------------------------------------------------ 네트워크 인터페이스
/******************************************************************************************
 사용 중인 네트워크 어댑터와 IPv4 주소를 구한다. g_only가 지정되어 있으면 그 주소만 찾는다.
 @return 어댑터 목록. 소켓은 아직 열지 않은 상태이다
******************************************************************************************/
std::vector<Iface> Enumerate() {
    std::vector<Iface> r;
    ULONG sz = 32768; std::vector<char> buf;
    ULONG rc;
    do {
        buf.resize(sz);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &sz);
    } while (rc == ERROR_BUFFER_OVERFLOW);
    if (rc) return r;
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK && g_only.empty()) continue;
        Iface i{INVALID_SOCKET, "", {}, {}, {}, {}};
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            in_addr ip = ((sockaddr_in*)u->Address.lpSockaddr)->sin_addr;
            char s[32]; inet_ntop(AF_INET, &ip, s, sizeof s);
            if (!g_only.empty() ? g_only != s : (ntohl(ip.s_addr) >> 16) == 0xA9FE) continue;  // 169.254.x.x 제외
            i.addrs.push_back(ip); i.prefix.push_back(u->OnLinkPrefixLength); i.key += (i.key.empty() ? "" : ", ") + std::string(s);
        }
        if (!i.addrs.empty()) r.push_back(i);
    }
    return r;
}

/***************************************************
 mDNS 소켓을 열고 멀티캐스트 그룹에 가입한다.
 @param i 열 어댑터. 성공하면 s에 소켓이 들어간다
 @return 성공하면 true. 실패하면 로그를 남기고 false
***************************************************/
bool Open(Iface& i) {
    i.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (i.s == INVALID_SOCKET) return false;
    BOOL on = TRUE; DWORD ttl = 255;
    setsockopt(i.s, SOL_SOCKET, SO_REUSEADDR, (char*)&on, sizeof on);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(5353); a.sin_addr = i.addrs[0];
    ip_mreq m{}; inet_pton(AF_INET, "224.0.0.251", &m.imr_multiaddr); m.imr_interface = i.addrs[0];
    if (bind(i.s, (sockaddr*)&a, sizeof a) ||
        setsockopt(i.s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (char*)&m, sizeof m) ||
        setsockopt(i.s, IPPROTO_IP, IP_MULTICAST_IF, (char*)&i.addrs[0], 4)) {
        Log("mDNS: %s 소켓 열기 실패 (%d)", i.key.c_str(), WSAGetLastError());
        closesocket(i.s);
        return false;
    }
    setsockopt(i.s, IPPROTO_IP, IP_MULTICAST_TTL, (char*)&ttl, sizeof ttl);
    setsockopt(i.s, IPPROTO_IP, IP_TTL, (char*)&ttl, sizeof ttl);
    setsockopt(i.s, IPPROTO_IP, IP_PKTINFO, (char*)&on, sizeof on);
    BOOL off = FALSE; DWORD got;   // ICMP port unreachable이 recvfrom 오류로 돌아오는 것을 막음
    WSAIoctl(i.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    return true;
}

/*************************************************
 보낸 주소가 이 어댑터와 같은 서브넷인지 확인한다.
 @param i 네트워크 어댑터
 @param from 보낸 주소
 @return 같은 서브넷이면 true
*************************************************/
bool OnLink(const Iface& i, in_addr from) {
    for (size_t k = 0; k < i.addrs.size(); ++k) {
        uint32_t mask = i.prefix[k] <= 0 ? 0 : ~0u << (32 - std::min(i.prefix[k], 32));
        if (((ntohl(from.s_addr) ^ ntohl(i.addrs[k].s_addr)) & mask) == 0) return true;
    }
    return false;
}
/***************************************************************************************
 패킷 하나를 받는다.
 받은 바이트 수. multicast: 224.0.0.251로 온 패킷인지
 @param i 받을 네트워크 어댑터
 @param buf 데이터를 받을 버퍼. 크기는 바뀌지 않는다
 @param from 보낸 주소를 받는다
 @param multicast 멀티캐스트로 온 패킷이면 true, 이 PC로 직접 온 패킷이면 false를 받는다
 @return 받은 바이트 수. 실패하면 -1
***************************************************************************************/
int Receive(const Iface& i, std::vector<uint8_t>& buf, sockaddr_in& from, bool& multicast) {
    static LPFN_WSARECVMSG recvMsg = nullptr;
    DWORD n = 0;
    if (!recvMsg) {
        GUID g = WSAID_WSARECVMSG;
        WSAIoctl(i.s, SIO_GET_EXTENSION_FUNCTION_POINTER, &g, sizeof g, &recvMsg, sizeof recvMsg, &n, nullptr, nullptr);
        if (!recvMsg) return -1;
    }
    alignas(WSACMSGHDR) char ctl[256];
    WSABUF b{(ULONG)buf.size(), (char*)buf.data()};
    WSAMSG m{(sockaddr*)&from, sizeof from, &b, 1, {sizeof ctl, ctl}, 0};
    if (recvMsg(i.s, &m, &n, nullptr, nullptr)) return -1;
    multicast = false;
    for (auto* c = WSA_CMSG_FIRSTHDR(&m); c; c = WSA_CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO)
            multicast = (ntohl(((in_pktinfo*)WSA_CMSG_DATA(c))->ipi_addr.s_addr) >> 28) == 14;
    return (int)n;
}

/************************************************************************
 네트워크 어댑터의 변화를 반영한다. 없어진 것은 닫고 새로 생긴 것은 연다.
 @return 없음
************************************************************************/
void RefreshInterfaces() {
    auto now = Enumerate();
    for (size_t k = 0; k < g_if.size();) {
        bool still = std::any_of(now.begin(), now.end(), [&](auto& x) { return x.key == g_if[k].key; });
        if (still) { ++k; continue; }
        closesocket(g_if[k].s);
        g_if.erase(g_if.begin() + k);
    }
    for (auto& i : now) {
        if (std::any_of(g_if.begin(), g_if.end(), [&](auto& x) { return x.key == i.key; })) continue;
        if (g_if.size() >= FD_SETSIZE || !Open(i)) continue;
        Log("mDNS: 네트워크 %s 사용", i.key.c_str());
        g_if.push_back(i);
    }
}

/******************************************************************************************
 mDNS 스레드의 본체. g_stop이 true가 될 때까지 송수신을 반복하고, 끝날 때 goodbye를 보낸다.
 @return 없음
******************************************************************************************/
void Loop() {
    Ms nextIf = 0;
    std::vector<uint8_t> buf(65536);
    while (!g_stop) {
        if (GetTickCount64() >= nextIf) { RefreshInterfaces(); nextIf = GetTickCount64() + 10000; }
        for (auto& i : g_if) Tick(i);
        for (size_t k = 0; k < g_pending.size();) {
            Pending& p = g_pending[k];
            if (GetTickCount64() < p.due) { ++k; continue; }
            Ms again = 0;
            for (auto& i : g_if) if (i.key == p.iface) again = Answer(i, p);
            if (again) { p.due = again; ++k; } else g_pending.erase(g_pending.begin() + k);
        }
        Ms now = GetTickCount64(), until = now + 300;
        for (auto& p : g_pending) until = std::min(until, p.due);
        for (auto& i : g_if) for (auto& [n, st] : i.names) if (!st.ready || st.announces < 2) until = std::min(until, st.next);
        long wait = until > now ? (long)(until - now) : 1;
        if (g_if.empty()) { Sleep(wait); continue; }
        fd_set fs; FD_ZERO(&fs);
        for (auto& i : g_if) FD_SET(i.s, &fs);
        timeval tv{0, wait * 1000};
        if (select(0, &fs, nullptr, nullptr, &tv) <= 0) continue;
        for (auto& i : g_if) {
            if (!FD_ISSET(i.s, &fs)) continue;
            sockaddr_in from{}; bool multicast = false;
            int n = Receive(i, buf, from, multicast);
            Message m;
            if (n < 12 || !Decode(buf.data(), n, m)) continue;
            if (m.flags & 0x780F) continue;                             // OPCODE, RCODE가 0이 아니면 무시 (18.3, 18.11절)
            if (!multicast && !OnLink(i, from.sin_addr)) continue;      // 직접 온 패킷은 같은 서브넷만 (5.5, 11절)
            uint64_t h = Fnv64(std::string((char*)buf.data(), n));
            Ms t = GetTickCount64();
            if (std::any_of(g_mine.begin(), g_mine.end(), [&](auto& x) { return x.first == h && t - x.second < 10000; })) continue;
            if (!multicast) for (auto& q : m.qs) q.cls |= 0x8000;       // 직접 온 질의는 QU처럼 처리 (5.5절)
            if (!(m.flags & 0x8000)) OnQuery(i, m, from);
            else if (ntohs(from.sin_port) == 5353) OnResponse(i, m);    // 5353이 아닌 응답은 무시 (6절)
        }
    }
    for (auto& i : g_if) {
        for (auto& [n, st] : i.names) if (st.ready) Goodbye(i, st.last);
        closesocket(i.s);
    }
    g_if.clear();
}
}  // namespace

/****************************************************************************************
 이 서비스가 쓰는 호스트 이름을 구한다. 충돌하면 바뀔 수 있으므로 필요할 때마다 호출한다.
 @return ".local"을 뺀 이름
****************************************************************************************/
std::string MdnsHost() { std::lock_guard lk(g_mx); return ActualName(kHostId); }
/*************************************************
 프린터가 실제로 광고되는 이름을 구한다.
 @param instance MdnsService::instance에 넣은 이름
 @return 충돌로 붙은 번호까지 반영한 이름
*************************************************/
std::string MdnsName(const std::string& instance) { std::lock_guard lk(g_mx); return ActualName(instance); }
/***********************************************************************************
 저장해 둔 이름을 읽고 mDNS 스레드를 시작한다. WSAStartup() 다음에 한 번만 호출한다.
 @param only 이 IPv4 주소에서만 동작한다. 비어 있으면 모든 네트워크
 @param file 충돌로 바뀐 이름을 저장할 파일. 비어 있으면 저장하지 않는다
 @return 없음
***********************************************************************************/
void MdnsStart(const std::string& only, const std::wstring& file) {
    g_only = only; g_file = file;
    std::ifstream f(file.c_str(), std::ios::binary);
    std::string l;
    while (std::getline(f, l))
        if (size_t t = l.find('\t'); t != l.npos)
            if (int n = atoi(l.c_str()); n > 1 && n < 1000) g_suffix[t + 1 == l.size() ? kHostId : l.substr(t + 1)] = n;
    g_thread = std::thread(Loop);
}
/**********************************************************************************************
 광고할 프린터 목록을 바꾼다. 여러 스레드에서 불러도 되며, 바뀐 내용은 mDNS 스레드가 곧 알린다.
 @param s 새 목록. 빠진 프린터는 goodbye를 보낸다
 @return 없음
**********************************************************************************************/
void MdnsUpdate(std::vector<MdnsService> s) { std::lock_guard lk(g_mx); g_services = std::move(s); }
/***************************************************************************
 광고를 켜거나 끈다.
 @param on false면 goodbye를 보내고 멈추며, true면 probing부터 다시 시작한다
 @return 없음
***************************************************************************/
void MdnsEnable(bool on) { std::lock_guard lk(g_mx); g_on = on; }
/******************************************************************
 mDNS 스레드가 끝나기를 기다린다. 먼저 g_stop을 true로 바꿔야 한다.
 @return 없음
******************************************************************/
void MdnsStop() { if (g_thread.joinable()) g_thread.join(); }
