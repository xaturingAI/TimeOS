#!/usr/bin/env python3
# PROJECT:  TimeOS
# LICENSE:  GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:  Regenerate every icon and bitmap that shows the TimeOS clock mark
#           from make-clock.py. Run from anywhere; writes into the source tree.
#
# Needs: python3 with Pillow, rsvg-convert (librsvg), the Roboto Bold font.
# Usage: media/graphics/branding/make-icons.py [--font PATH]
import io
import os
import subprocess
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
FONT = sys.argv[sys.argv.index("--font") + 1] if "--font" in sys.argv else \
    subprocess.run(["fc-match", "-f", "%{file}", "Roboto:bold"],
                   capture_output=True, text=True, check=True).stdout

START_COLORS = {"color": "#0161B6", "hover": "#3481C5", "pressed": "#014E92"}


def clock_svg(*args):
    return subprocess.run([sys.executable, os.path.join(HERE, "make-clock.py"), *args],
                          capture_output=True, text=True, check=True).stdout


def render(svg, width, height=None):
    cmd = ["rsvg-convert", "-w", str(width), "-h", str(height or width)]
    png = subprocess.run(cmd, input=svg.encode(), capture_output=True, check=True).stdout
    return Image.open(io.BytesIO(png)).convert("RGBA")


def clock(size, style=None):
    if style is None:
        style = "--icon" if size < 72 else ()
    args = [style] if isinstance(style, str) else list(style)
    return render(clock_svg(*args), size)


def out(rel):
    return os.path.join(ROOT, rel)


def text_image(text, height, color):
    """Text whose capital letters are `height` pixels tall, trimmed to its ink."""
    font = ImageFont.truetype(FONT, int(height * 1.42))
    box = font.getbbox(text)
    img = Image.new("RGBA", (box[2] + 4, box[3] + 4), (0, 0, 0, 0))
    ImageDraw.Draw(img).text((2, 2), text, font=font, fill=color)
    return img.crop(img.getbbox())


def wordmark(size, bg, mark, text_height, top, gap):
    """A clock above the word TimeOS, centred, on a solid background."""
    img = Image.new("RGBA", size, bg)
    word = text_image("TimeOS", text_height, (255, 255, 255, 255))
    img.alpha_composite(mark, ((size[0] - mark.width) // 2, top))
    img.alpha_composite(word, ((size[0] - word.width) // 2, top + mark.height + gap))
    return img.convert("RGB")


def save_ico(rel, sizes, style):
    frames = [clock(s, style) for s in sizes]
    big = frames[-1]
    big.save(out(rel), format="ICO", sizes=[(s, s) for s in sizes],
             append_images=frames[:-1])


def start_button():
    """Explorer's Start button: the flat clock in the 32-unit Start canvas."""
    d = os.path.join(ROOT, "media", "graphics", "start-button")
    for state, color in START_COLORS.items():
        inner = clock_svg("--flat", color).split("\n", 2)[2].rsplit("</svg>", 1)[0]
        scale, offset = (0.06025, 3.95) if state == "pressed" else (0.065, 3.0)
        svg = ('<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 32 32">\n'
               f'<g transform="translate({offset} {offset}) scale({scale})">\n{inner}</g>\n</svg>\n')
        with open(os.path.join(d, f"timeos-start-{state}.svg"), "w") as f:
            f.write(svg)
        aligned = svg.replace('width="32" height="32" viewBox="0 0 32 32"',
                              'width="40" height="40" viewBox="-4 -4 40 40"', 1)
        name = "default" if state == "color" else state
        render(aligned, 640).save(os.path.join(d, f"{name}.png"), optimize=True)


def boot_menu_logo():
    """48x42 premultiplied RGBA for the FreeLdr and boot manager menus."""
    img = Image.new("RGBA", (48, 42), (0, 0, 0, 0))
    img.alpha_composite(clock(42, "--icon"), (3, 0))
    src, raw = img.tobytes(), bytearray()
    for i in range(0, len(src), 4):
        r, g, b, a = src[i:i + 4]
        raw += bytes((r * a // 255, g * a // 255, b * a // 255, a))
    for rel in ("boot/freeldr/freeldr/ui/assets/logo.rgba", "bootloader/gui/assets/logo.rgba"):
        with open(out(rel), "wb") as f:
            f.write(raw)


def main():
    # Setup wizard sidebar: the clock where LiberNT's square was (centre 82,157).
    side = Image.new("RGBA", (164, 400), (0, 0, 0, 255))
    mark = clock(108)
    side.alpha_composite(mark, (82 - mark.width // 2, 157 - mark.height // 2))
    side.convert("RGB").save(out("base/setup/tmsetup/res/watermark.bmp"))

    # Logon screen saver and LogonUI: clock above the word TimeOS.
    wordmark((205, 164), (0, 0, 0, 255), clock(54), 30, 34, 8).save(
        out("base/applications/screensavers/logon/res/0.bmp"))
    wordmark((137, 86), (108, 148, 227, 255), clock(32), 22, 12, 6).save(
        out("base/system/logonui/res/123.bmp"))

    # Icons.
    save_ico("base/shell/explorer/res/ico/258.ico",
             [16, 20, 24, 28, 32, 36, 40, 48, 64], ("--flat", "#0161B6"))
    for rel in ("base/applications/osk/res/reactos.ico",
                "base/shell/progman/res/roslogo.ico",
                "win32ss/user/user32/resources/oic_reactos.ico"):
        save_ico(rel, [16, 24, 32, 48], "--icon")

    start_button()
    boot_menu_logo()


if __name__ == "__main__":
    main()
