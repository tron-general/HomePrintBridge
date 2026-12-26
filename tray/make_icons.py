# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 keunsoolee
# ******************************************************
# 파일: tray/make_icons.py
# 기능: 켜짐/꺼짐 아이콘 파일(on.ico, off.ico)을 만든다.
# 버전: 1.0.0
#
# [수정 이력]
# 1.0.0  2026-12-25  최초 작성
# ******************************************************
"""알림 영역 아이콘 생성 (직접 그린 프린터 그림). 필요 패키지: pillow"""
import os
from PIL import Image, ImageDraw
here = os.path.dirname(os.path.abspath(__file__))
# *****************************************************
# 프린터 그림을 1024x1024로 그린다.
# on: True면 켜짐(파랑), False면 꺼짐(회색에 빨간 사선)
# 반환: RGBA 이미지
# *****************************************************
def draw(on):
    k = 1024; im = Image.new("RGBA", (k, k), (0, 0, 0, 0)); d = ImageDraw.Draw(im); u = k / 32
    r = lambda a, b, c, e, f, rad=0: d.rounded_rectangle((a*u, b*u, c*u, e*u), rad*u, fill=f)
    bg, fg = ((0, 110, 220), (255, 255, 255)) if on else ((120, 124, 130), (225, 227, 230))
    r(0, 0, 32, 32, bg, 7)
    r(9, 5, 23, 12, fg, 1); r(5, 11, 27, 22, fg, 2.5); r(8, 17, 24, 28, bg, 1); r(10, 19, 22, 27, fg, 1)
    if on: r(22, 13.4, 24.6, 16, (40, 190, 90), 1.3)
    else:
        d.line((5*u, 27*u, 27*u, 5*u), fill=bg, width=int(6*u)); d.line((5*u, 27*u, 27*u, 5*u), fill=(235, 80, 70), width=int(3*u))
    return im
for n, on in (("on", True), ("off", False)):
    draw(on).resize((256, 256), Image.LANCZOS).save(os.path.join(here, n + ".ico"), sizes=[(s, s) for s in (16, 20, 24, 32, 40, 48, 64, 256)])
