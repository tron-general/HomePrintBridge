# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 keunsoolee
# ********************************************************************************************
# 파일: CMakeLists.txt
# 기능: 서비스와 아이콘 프로그램의 CMake 빌드 설정.
# 버전: 1.1.0
#
# [수정 이력]
# 1.0.0  2026-12-25  최초 작성
# 1.1.0  2026-12-26  프로그램 버전을 1.1.0으로 올림
#                    프린터별 설정 파일 추가 (src/settings.cpp, tray/settings.cpp)
#                    새 기기 허용 파일 추가 (src/devices.cpp, tray/devices.cpp, tray/pipe.cpp)
# ********************************************************************************************
cmake_minimum_required(VERSION 3.20)
project(HomePrintBridge VERSION 1.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# CRT 정적 링크: 대상 PC에 VC++ 재배포 패키지가 필요 없음
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# 리소스 컴파일러도 UTF-8로 읽게 한다 (product.h의 한글 주석)
set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} /c65001")

# 실행 파일에 소스 폴더 경로가 남지 않게 한다
file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" SRC_NATIVE)

add_executable(HomePrintBridge
  src/main.cpp src/common.cpp src/ipp.cpp src/mdns.cpp src/server.cpp src/settings.cpp src/devices.cpp
  src/launcher.cpp src/datadir.cpp src/upgrade.cpp src/worker.cpp src/render.cpp src/sandbox.cpp src/raster.cpp src/app.rc)

target_compile_definitions(HomePrintBridge PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
  APP_VERSION="${PROJECT_VERSION}")
target_compile_options(HomePrintBridge PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:/W4 /utf-8 /EHsc /permissive- /guard:cf /MP>
  $<$<COMPILE_LANGUAGE:CXX>:/d1trimfile:${SRC_NATIVE}>)
target_link_options(HomePrintBridge PRIVATE /guard:cf)
target_link_libraries(HomePrintBridge PRIVATE
  ws2_32 iphlpapi winspool gdi32 user32 advapi32 shell32 ole32 oleaut32
  wtsapi32 userenv shcore windowscodecs windowsapp)

# 알림 영역 아이콘과 켜기/끄기 창
add_executable(HomePrintTray WIN32 tray/tray.cpp tray/settings.cpp tray/devices.cpp tray/pipe.cpp tray/tray.rc tray/tray.manifest)
target_compile_definitions(HomePrintTray PRIVATE UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(HomePrintTray PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:/W4 /utf-8 /EHsc /permissive- /guard:cf>
  $<$<COMPILE_LANGUAGE:CXX>:/d1trimfile:${SRC_NATIVE}>)
target_link_options(HomePrintTray PRIVATE /guard:cf)
target_link_libraries(HomePrintTray PRIVATE user32 gdi32 gdiplus advapi32 shell32 ole32 comctl32)
