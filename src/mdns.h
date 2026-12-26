// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/***********************************************
 파일: src/mdns.h
 기능: 프린터 광고 기능의 자료형과 함수 선언.
       mDNS / DNS-SD 응답기 (RFC 6762, RFC 6763)
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
***********************************************/
#pragma once
#include <string>
#include <vector>

/*******************************************************************
 네트워크에 광고할 프린터 하나. 목록을 만들어 MdnsUpdate()에 넘긴다.
*******************************************************************/
struct MdnsService {
    std::string instance;            // 아이폰에 표시되는 이름 (UTF-8, 최대 63바이트)
    int port = 631;
    std::vector<std::string> txt;    // "key=value". {host}는 실제 호스트 이름으로 바뀐다
};

std::string MdnsHost();              // 이 서비스 전용 호스트 이름 (".local" 제외)
std::string MdnsName(const std::string& instance);   // 충돌로 바뀌었을 수 있는 실제 서비스 이름
void MdnsStart(const std::string& onlyInterface, const std::wstring& nameFile);
void MdnsUpdate(std::vector<MdnsService> services);
void MdnsEnable(bool on);            // 끄면 goodbye를 보내고 광고를 멈추며, 켜면 probing부터 다시 시작
void MdnsStop();                     // goodbye 패킷을 보내고 종료
