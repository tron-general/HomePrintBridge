// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/****************************************
 파일: tray/settings.h
 기능: 프린터 설정 창을 여는 함수의 선언.
 버전: 1.1.0

 [수정 이력]
 1.1.0  2026-12-25  최초 작성
****************************************/
#pragma once
#include <windows.h>
#include <string>

void OpenPrinterSettings(HINSTANCE inst, HWND owner, DWORD servicePid, const std::wstring& display);
HWND PrinterSettingsWindow();
