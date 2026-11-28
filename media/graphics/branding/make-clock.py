#!/usr/bin/env python3
# PROJECT:  TimeOS
# LICENSE:  GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:  Generate the TimeOS clock mark (an antique clock face with
#           arrow-tipped hands at 10:08) as SVG. Original artwork.
#
# Usage: make-clock.py [--mono] > timeos-clock.svg
#   --mono   white/blue line version for 16-color boot screens
import math
import sys

MONO = "--mono" in sys.argv
C = 200  # centre of the 400x400 view box

if MONO:
    bezel, bezel_edge, face, face_edge = "#000000", "#FFFFFF", "#000000", "#FFFFFF"
    tick, numeral, hand, cap, cap_dot = "#FFFFFF", "#FFFFFF", "#0161B6", "#FFFFFF", "#0161B6"
else:
    bezel, bezel_edge, face, face_edge = "url(#brass)", "#4A2E08", "url(#ivory)", "#7A5520"
    tick, numeral, hand, cap, cap_dot = "#2B1A08", "#2B1A08", "#1C1209", "url(#brass)", "#1C1209"

out = []
w = out.append
w('<svg xmlns="http://www.w3.org/2000/svg" width="400" height="400" viewBox="0 0 400 400">')
w('  <title>TimeOS clock</title>')
if not MONO:
    w('  <defs>')
    w('    <linearGradient id="brass" x1="0" y1="0" x2="1" y2="1">')
    w('      <stop offset="0" stop-color="#F3D98A"/><stop offset="0.45" stop-color="#C8962F"/>')
    w('      <stop offset="0.75" stop-color="#9A6A1C"/><stop offset="1" stop-color="#E2BF6A"/>')
    w('    </linearGradient>')
    w('    <radialGradient id="ivory" cx="0.42" cy="0.38" r="0.75">')
    w('      <stop offset="0" stop-color="#FFFCF2"/><stop offset="0.8" stop-color="#F1E4C3"/>')
    w('      <stop offset="1" stop-color="#E2CFA0"/>')
    w('    </radialGradient>')
    w('  </defs>')

# Bezel and face
w(f'  <circle cx="{C}" cy="{C}" r="192" fill="{bezel}" stroke="{bezel_edge}" stroke-width="6"/>')
w(f'  <circle cx="{C}" cy="{C}" r="164" fill="{face}" stroke="{face_edge}" stroke-width="5"/>')
w(f'  <circle cx="{C}" cy="{C}" r="150" fill="none" stroke="{tick}" stroke-width="2"/>')

# Minute and hour ticks
for i in range(60):
    a = math.radians(i * 6)
    hour = i % 5 == 0
    r1 = 130 if hour else 140
    sx, sy = C + r1 * math.sin(a), C - r1 * math.cos(a)
    ex, ey = C + 150 * math.sin(a), C - 150 * math.cos(a)
    w(f'  <line x1="{sx:.2f}" y1="{sy:.2f}" x2="{ex:.2f}" y2="{ey:.2f}" stroke="{tick}" '
      f'stroke-width="{7 if hour else 2.5}" stroke-linecap="butt"/>')

# Roman numerals
roman = ["XII", "I", "II", "III", "IIII", "V", "VI", "VII", "VIII", "IX", "X", "XI"]
for i, n in enumerate(roman):
    a = math.radians(i * 30)
    x, y = C + 106 * math.sin(a), C - 106 * math.cos(a)
    size = 30 if len(n) <= 2 else (27 if len(n) == 3 else 24)
    w(f'  <text x="{x:.2f}" y="{y + size * 0.36:.2f}" font-family="DejaVu Serif, serif" '
      f'font-weight="bold" font-size="{size}" text-anchor="middle" fill="{numeral}">{n}</text>')


def hand_path(length, width, head, tail):
    """A hand pointing up from the centre: tail counterweight, shaft, arrow head."""
    hw, hh = width / 2, head
    return (f"M {C - hw} {C + tail} L {C - hw} {C - length + hh} "
            f"L {C - hh * 0.75} {C - length + hh} L {C} {C - length} "
            f"L {C + hh * 0.75} {C - length + hh} L {C + hw} {C - length + hh} "
            f"L {C + hw} {C + tail} Z")


# 10:08: hour hand at -56 degrees, minute hand at +48, both between numerals.
w(f'  <path d="{hand_path(80, 12, 28, 22)}" fill="{hand}" transform="rotate(-56 {C} {C})"/>')
w(f'  <path d="{hand_path(128, 8, 26, 30)}" fill="{hand}" transform="rotate(48 {C} {C})"/>')
w(f'  <circle cx="{C}" cy="{C}" r="15" fill="{cap}" stroke="{bezel_edge if not MONO else hand}" stroke-width="3"/>')
w(f'  <circle cx="{C}" cy="{C}" r="5" fill="{cap_dot}"/>')
w('</svg>')
print("\n".join(out))
