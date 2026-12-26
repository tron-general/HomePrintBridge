// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*****************************************************************************
 파일: src/devices.h
 기능: 인쇄를 허용하거나 거부한 기기의 목록과 기기 구분(MAC 주소) 함수의 선언.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
*****************************************************************************/
#pragma once
#include <functional>
#include <map>
#include <string>

/**********************************************************************************************************
 접속한 기기. mac은 이웃 테이블에서 찾은 주소이고 알 수 없으면 비어 있다. self는 이 PC에서 접속한 경우이다.
**********************************************************************************************************/
struct Device { std::string ip, mac; bool self = false; };
/***************************************************************************************************************************
 저장되는 기기 하나. allow가 false면 거부한 기기이고, 다시 인쇄하면 또 묻는다. time은 마지막 요청 시각(1970년부터의 초)이다.
***************************************************************************************************************************/
struct KnownDevice { bool allow = false; std::string name, ip; long long time = 0; };
/****************************************************************************************
 저장되는 기기 설정. ask가 true면 허용한 기기만 묻지 않고 인쇄한다. known의 키는 MAC이다.
****************************************************************************************/
struct DeviceList { bool ask = true; std::map<std::string, KnownDevice> known; };

Device FindDevice(const std::string& ip, const std::string& localIp, const std::wstring& dir);
std::string CleanName(const std::string& name);
std::string MaskMac(const std::string& mac);
bool ValidMac(const std::string& mac);
void LoadDevices(const std::wstring& file);
DeviceList Devices();
bool DeviceAllowed(const Device& d);
bool AddDevice(DeviceList& list, const Device& d, bool allow, const std::string& name);
void TouchDevice(const Device& d);
std::string ChangeDevices(const std::wstring& file, const std::function<std::string(DeviceList&)>& change);
void SaveTouched(const std::wstring& file);
unsigned long HoldMs(const std::wstring& dir);
