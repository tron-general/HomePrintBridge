# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 keunsoolee
# **************************************************************
# 파일: build.ps1
# 기능: 프로그램을 빌드하고 설치 파일을 만든다.
#       빌드: powershell -ExecutionPolicy Bypass -File build.ps1
# 버전: 1.0.0
#
# [수정 이력]
# 1.0.0  2026-12-25  최초 작성
# **************************************************************
param([ValidateSet('Release','Debug')][string]$Config = 'Release', [switch]$NoInstaller)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio 2022 (C++ workload) not found' }
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" }
& $cmake -S $root -B "$root\build" -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE) { throw 'cmake configure failed' }
& $cmake --build "$root\build" --config $Config --parallel
if ($LASTEXITCODE) { throw 'build failed' }
if ($NoInstaller -or $Config -ne 'Release') { return }

$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found' }
& $iscc /Qp "$root\installer\HomePrintBridge.iss"
if ($LASTEXITCODE) { throw 'installer build failed' }
Get-ChildItem "$root\dist"
