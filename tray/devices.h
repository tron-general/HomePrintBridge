// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/******************************************************************
 파일: tray/devices.h
 기능: 기기 목록 창과, 허용을 기다리는 기기를 조회하는 함수의 선언.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
******************************************************************/
#pragma once
#include <windows.h>
#include <string>
#include <vector>

/***************************************************************************************************************************
 기기 하나. wait가 0이 아니면 허용을 기다리는 중이며 값은 대기 항목 번호이다. claimed는 기기가 알린 이름이라 위조할 수 있다.
***************************************************************************************************************************/
struct DeviceRow {
    int wait = 0, jobs = 0; bool allow = false, known = false;      // known: 목록에 저장된 기기
    std::string mac; std::wstring name, claimed, ip, printer; long long time = 0;
};
bool FetchDevices(DWORD servicePid, std::vector<DeviceRow>& rows, bool& ask, std::string& raw, std::wstring& error);
void OpenDevices(HINSTANCE inst, HWND owner, DWORD servicePid);
void RefreshDevices(DWORD servicePid);
HWND DevicesWindow();
