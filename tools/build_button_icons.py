"""Builds the button icon atlas for ButtonIcons.ixx.

The icons are drawn here in the style of the console versions' button icons (thin outlines in the front end's pale
green, 32 x 32 units): a ring with the button's symbol or letter, framed labels for the shoulder buttons, a d-pad of
four wedges with the pressed ones filled. They are original drawings; nothing is taken from the console discs.
Every icon is one colour plus a coverage mask, so the atlas is stored as an 8-bit mask with one colour per icon.
The SVGs (also written to assets/icons for reference) are drawn by a headless Edge on a transparent page.

Usage: python -I tools/build_button_icons.py   (writes source/NFSUnderground2.WidescreenFix/ButtonIconsData.h
                                                and assets/icons/button_icons_preview.png)
"""
import os, subprocess, sys, tempfile
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ICONS = os.path.join(ROOT, "assets", "icons")
OUT_H = os.path.join(ROOT, "source", "NFSU2UltimateFix", "ButtonIconsData.h")
EDGE = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"

COLOUR = (184, 212, 152)        # the front end's pale green
CELL = 94                       # pixels for the 34-unit box (32 + 1 unit of room on each side)
GAP = 6                         # transparent pixels between icons (keeps the small mip levels apart)
ATLAS_W = 1024
INK = "#FFFFFF"
STROKE = 2.3

FONT = "font-family:Arial,Helvetica,sans-serif;font-weight:700"


def ring(inner):
    return '<circle cx="16" cy="16" r="13.2" fill="none" stroke="%s" stroke-width="%s"/>%s' % (INK, STROKE, inner)


def letter(text, size=14.5, dy=0.0):
    return ('<text x="16" y="%.2f" text-anchor="middle" dominant-baseline="central" fill="%s" style="%s;font-size:%.1fpx">%s</text>'
            % (16 + dy, INK, FONT, size, text))


def frame(text):
    return ('<rect x="3" y="8.5" width="26" height="15" rx="1.5" fill="none" stroke="%s" stroke-width="%s"/>' % (INK, STROKE)
            + letter(text, 11.5, 0.3))



# one arm of the d-pad, pointing up into the middle; rotated for the others
ARM = "M11.5 3 H20.5 V9.5 L16 14 L11.5 9.5 Z"


def dpad(filled):
    out = []
    for name, angle in (("up", 0), ("right", 90), ("down", 180), ("left", 270)):
        style = 'fill="%s"' % INK if name in filled else 'fill="none" stroke="%s" stroke-width="1.7" stroke-linejoin="round"' % INK
        out.append('<path d="%s" transform="rotate(%d 16 16)" %s/>' % (ARM, angle, style))
    return "".join(out)


SYMBOLS = {
    "triangle": '<path d="M16 9.2 L22.3 20.6 H9.7 Z" fill="none" stroke="%s" stroke-width="%s" stroke-linejoin="round"/>' % (INK, STROKE),
    "circle":   '<circle cx="16" cy="16" r="5.8" fill="none" stroke="%s" stroke-width="%s"/>' % (INK, STROKE),
    "cross":    '<path d="M11.4 11.4 L20.6 20.6 M20.6 11.4 L11.4 20.6" stroke="%s" stroke-width="%s" stroke-linecap="round"/>' % (INK, STROKE),
    "square":   '<rect x="10.6" y="10.6" width="10.8" height="10.8" rx="1" fill="none" stroke="%s" stroke-width="%s"/>' % (INK, STROKE),
}
# Xbox: a plus with the pressed arm filled, triggers in a square frame
PLUS = "M12 3 H20 V12 H29 V20 H20 V29 H12 V20 H3 V12 H12 Z"
PLUS_ARM = {"up": "M12 3 H20 V12 L16 15 L12 12 Z", "right": "M29 12 V20 H20 L17 16 L20 12 Z",
            "down": "M20 29 H12 V20 L16 17 L20 20 Z", "left": "M3 20 V12 H12 L15 16 L12 20 Z"}


def plus(filled):
    out = '<path d="%s" fill="none" stroke="%s" stroke-width="1.9" stroke-linejoin="round"/>' % (PLUS, INK)
    if filled == "all":
        return '<path d="%s" fill="%s"/>' % (PLUS, INK)
    return out + '<path d="%s" fill="%s"/>' % (PLUS_ARM[filled], INK)


def square_frame(text):
    return ('<rect x="5.5" y="5.5" width="21" height="21" rx="1.5" fill="none" stroke="%s" stroke-width="%s"/>' % (INK, STROKE)
            + letter(text, 11.5, 0.3))


# PS5: Options = three bars, Create = three short strokes fanning upwards
PS_OPTIONS = ring('<path d="M10.5 11.5 H21.5 M10.5 16 H21.5 M10.5 20.5 H21.5" stroke="%s" stroke-width="2.1" stroke-linecap="round"/>' % INK)
PS_CREATE = ring('<path d="M16 9 V18.5 M10 11.5 L13.6 19.5 M22 11.5 L18.4 19.5" stroke="%s" stroke-width="2.1" stroke-linecap="round"/>' % INK)

# Xbox One / Series: Menu = three bars, View = two overlapping windows
XB_MENU = ring('<path d="M10.5 11.5 H21.5 M10.5 16 H21.5 M10.5 20.5 H21.5" stroke="%s" stroke-width="2.1" stroke-linecap="round"/>' % INK)
XB_VIEW = ring('<rect x="9.5" y="10" width="9" height="7.5" rx="0.8" fill="none" stroke="%s" stroke-width="1.9"/>'
               '<rect x="13.5" y="14.5" width="9" height="7.5" rx="0.8" fill="%s" stroke="%s" stroke-width="1.9"/>' % (INK, INK, INK))


ICON_LIST = [
    ("XB_A", ring(letter("A"))), ("XB_B", ring(letter("B"))), ("XB_X", ring(letter("X"))), ("XB_Y", ring(letter("Y"))),
    ("XB_LB", frame("LB")), ("XB_RB", frame("RB")), ("XB_LT", square_frame("LT")), ("XB_RT", square_frame("RT")),
    ("XB_DPAD", plus("all")), ("XB_DLEFT", plus("left")), ("XB_DUP", plus("up")),
    ("XB_DRIGHT", plus("right")), ("XB_DDOWN", plus("down")),
    ("XB_LS", ring(letter("L"))), ("XB_RS", ring(letter("R"))), ("XB_L3", ring(letter("LS", 12))), ("XB_R3", ring(letter("RS", 12))),
    ("XB_MENU", XB_MENU), ("XB_VIEW", XB_VIEW),
    ("PS_CROSS", ring(SYMBOLS["cross"])), ("PS_CIRCLE", ring(SYMBOLS["circle"])), ("PS_SQUARE", ring(SYMBOLS["square"])),
    ("PS_TRIANGLE", ring(SYMBOLS["triangle"])),
    ("PS_L1", frame("L1")), ("PS_R1", frame("R1")), ("PS_L2", frame("L2")), ("PS_R2", frame("R2")),
    ("PS_DPAD", dpad({"up", "right", "down", "left"})), ("PS_DUP", dpad({"up"})), ("PS_DRIGHT", dpad({"right"})),
    ("PS_DDOWN", dpad({"down"})), ("PS_DLEFT", dpad({"left"})),
    ("PS_LS", ring(letter("L"))), ("PS_RS", ring(letter("R"))), ("PS_L3", ring(letter("L3", 12))), ("PS_R3", ring(letter("R3", 12))),
    ("PS_OPTIONS", PS_OPTIONS), ("PS_SHARE", PS_CREATE),
]


def svg(body, size):
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="-1 -1 34 34">%s</svg>' % (size, size, body))


def main():
    tmp = tempfile.mkdtemp(prefix="btnicons_")
    os.makedirs(os.path.join(ICONS, "svg"), exist_ok=True)
    cols = ATLAS_W // (CELL + GAP)
    rows = (len(ICON_LIST) + cols - 1) // cols
    sheet_w, sheet_h = cols * (CELL + GAP) + GAP, rows * (CELL + GAP) + GAP
    parts = []
    for i, (name, body) in enumerate(ICON_LIST):
        with open(os.path.join(ICONS, "svg", name + ".svg"), "w", encoding="utf-8", newline="\n") as f:
            f.write(svg(body, 32) + "\n")
        x, y = GAP + (i % cols) * (CELL + GAP), GAP + (i // cols) * (CELL + GAP)
        parts.append('<div style="position:absolute;left:%dpx;top:%dpx">%s</div>' % (x, y, svg(body, CELL)))
    html = os.path.join(tmp, "sheet.html")
    with open(html, "w", encoding="utf-8") as f:
        f.write('<html><body style="margin:0;background:transparent">%s</body></html>' % "".join(parts))
    png = os.path.join(tmp, "sheet.png")
    subprocess.run([EDGE, "--headless", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
                    "--default-background-color=00000000", "--window-size=%d,%d" % (sheet_w, sheet_h),
                    "--screenshot=" + png, "file:///" + html.replace("\\", "/")], check=True, capture_output=True, timeout=120)
    sheet = Image.open(png).convert("RGBA")

    atlas_h = 1
    while atlas_h < sheet_h:
        atlas_h *= 2
    mask = bytearray(ATLAS_W * atlas_h)
    alpha = sheet.getchannel("A")
    for j in range(sheet_h):
        for i in range(min(sheet_w, ATLAS_W)):
            mask[j * ATLAS_W + i] = alpha.getpixel((i, j))
    preview = Image.new("RGBA", (ATLAS_W, atlas_h), (40, 44, 52, 255))
    tint = Image.new("RGBA", (ATLAS_W, atlas_h), COLOUR + (255,))
    preview.paste(tint, (0, 0), Image.frombytes("L", (ATLAS_W, atlas_h), bytes(mask)))
    preview.save(os.path.join(ICONS, "button_icons_preview.png"))

    # zero-run compression: 0x00 n = n zero bytes, anything else is literal
    rle = bytearray()
    k = 0
    while k < len(mask):
        if mask[k] == 0:
            n = 1
            while k + n < len(mask) and mask[k + n] == 0 and n < 255:
                n += 1
            rle += bytes((0, n))
            k += n
        else:
            rle.append(mask[k])
            k += 1

    with open(OUT_H, "w", encoding="ascii", newline="\r\n") as f:
        f.write("// Generated by tools/build_button_icons.py (icons drawn there, in the console versions' style).\n")
        f.write("// Coverage mask of the button icon atlas, zero runs packed as {0, count}.\n")
        f.write("#pragma once\n\n")
        f.write("constexpr int kIconAtlasW = %d, kIconAtlasH = %d;\n\n" % (ATLAS_W, atlas_h))
        f.write("// x, y, w, h in atlas pixels; width and height in icon units (32 = one round button); colour 0xRRGGBB\n")
        f.write("struct ButtonIconDef { const char* name; uint16_t x, y, w, h; float wu, hu; uint32_t colour; };\n")
        f.write("constexpr ButtonIconDef kButtonIcons[] = {\n")
        for i, (name, _) in enumerate(ICON_LIST):
            x, y = GAP + (i % cols) * (CELL + GAP), GAP + (i // cols) * (CELL + GAP)
            f.write('    { "%s", %d, %d, %d, %d, 34.0f, 34.0f, 0x%02X%02X%02X },\n' % (name, x, y, CELL, CELL, *COLOUR))
        f.write("};\n\n")
        f.write("constexpr unsigned char kIconAtlasRle[%d] = {\n" % len(rle))
        for k in range(0, len(rle), 32):
            f.write("    " + ",".join(str(b) for b in rle[k:k + 32]) + ",\n")
        f.write("};\n")
    print("atlas %dx%d, %d icons, rle %d bytes" % (ATLAS_W, atlas_h, len(ICON_LIST), len(rle)))


if __name__ == "__main__":
    sys.exit(main())
