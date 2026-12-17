# Draws ASMReborn's PlayStation and Nintendo button pictures for the game's two fonts and writes
# ASMReborn/data/ButtonIcons.asmricons, which the mod pastes over the game's Xbox button glyphs (buttons.cpp).
#
# The game draws its button prompts as glyphs of its fonts (Main.pkz: Font_Text_01, 1000x992, and Font_Title_01,
# 808x800): text such as "\JUMP\" becomes the glyph of the button bound to it. The glyphs replaced here, by their
# character codes: 0x600-0x603 the coloured X, A, B, Y; 0x61d-0x620 the grey X, A, B, Y; 0x604-0x607 LB, RB, LT,
# RT; 0x608 Back; 0x609 Start. glyph_boxes.json has each glyph's place in its font's picture (from the fonts'
# glyph tables: x of the glyph's left edge as drawn, top, x of its right edge, bottom). A glyph whose left edge
# lies right of its right edge is kept turned a quarter turn clockwise in the picture.
#
# The mod gives the game a PlayStation or Switch pad as an Xbox pad by the buttons' places (the bottom face button
# is A, the right one B, the left one X, the top one Y), so each Xbox glyph gets the button at that place; with
# "Swap A and B" the bottom and right ones change places.
#
# File: "ASMRBTN1", u32 count, then per picture: u8 style (1 PlayStation, 2 Nintendo), u8 swap (0, 1, or 2: both),
# u8 font (0 text, 1 title), u8 0, u16 code, u16 x, u16 y, u16 w, u16 h (pixels in the font's picture), then w*h
# RGBA bytes (straight alpha), rows top to bottom.
#
# Usage: python3 make_button_icons.py <out.asmricons> [preview folder]
import sys, os, json, struct, math
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
BOXES = json.load(open(os.path.join(HERE, 'glyph_boxes.json')))
FONT = '/usr/share/fonts/truetype/google-fonts/Poppins-Bold.ttf'
SS = 8   # supersampling

# colours, after the game's own glyphs
EDGE = (24, 26, 24, 255)          # outer edge
RING_GREY = (90, 93, 90, 255)     # the grey glyphs' rim
FILL_GREY = (206, 207, 206, 255)
INK_GREY = (99, 97, 99, 255)
RING_DARK = (20, 20, 22, 255)
FILL_DARK = (52, 52, 56, 255)
PS_COLOUR = {'cross': (110, 170, 240, 255), 'circle': (240, 92, 98, 255), 'square': (226, 140, 205, 255), 'triangle': (64, 214, 170, 255)}
NIN_INK = (240, 240, 240, 255)

# where each Xbox face glyph's button is on the pad
FACE = {0x600: 'left', 0x601: 'bottom', 0x602: 'right', 0x603: 'top', 0x61d: 'left', 0x61e: 'bottom', 0x61f: 'right', 0x620: 'top'}
PS_AT = {'bottom': 'cross', 'right': 'circle', 'left': 'square', 'top': 'triangle'}
NIN_AT = {'bottom': 'B', 'right': 'A', 'left': 'Y', 'top': 'X'}

def font(px):
    return ImageFont.truetype(FONT, max(1, int(px)))

def text_center(d, cx, cy, s, size, fill):
    f = font(size)
    l, t, r, b = d.textbbox((0, 0), s, font=f)
    d.text((cx - (l + r) / 2, cy - (t + b) / 2), s, font=f, fill=fill)

def face(w, h, dark, symbol, colour):
    """A round face button (supersampled size w x h); symbol: a PlayStation shape or a letter."""
    im = Image.new('RGBA', (w, h), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    D = min(w, h); cx, cy = w / 2, h / 2
    r = D / 2 - 1.2 * SS
    d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=EDGE)
    r1 = r - 0.9 * SS
    d.ellipse((cx - r1, cy - r1, cx + r1, cy + r1), fill=RING_DARK if dark else RING_GREY)
    r2 = r1 - 2.0 * SS
    d.ellipse((cx - r2, cy - r2, cx + r2, cy + r2), fill=FILL_DARK if dark else FILL_GREY)
    if not dark:   # the light inner rim the game's grey buttons have
        d.ellipse((cx - r2, cy - r2, cx + r2, cy + r2), outline=(167, 169, 167, 255), width=int(0.8 * SS))
    ink = colour
    sw = D * 0.115
    if symbol == 'cross':
        a = D * 0.2
        d.line((cx - a, cy - a, cx + a, cy + a), fill=ink, width=int(sw))
        d.line((cx - a, cy + a, cx + a, cy - a), fill=ink, width=int(sw))
        for x, y in ((cx - a, cy - a), (cx + a, cy + a), (cx - a, cy + a), (cx + a, cy - a)):
            d.ellipse((x - sw / 2, y - sw / 2, x + sw / 2, y + sw / 2), fill=ink)
    elif symbol == 'circle':
        rr = D * 0.215
        d.ellipse((cx - rr, cy - rr, cx + rr, cy + rr), outline=ink, width=int(sw * 0.95))
    elif symbol == 'square':
        a = D * 0.195
        d.rectangle((cx - a, cy - a, cx + a, cy + a), outline=ink, width=int(sw * 0.95))
    elif symbol == 'triangle':
        a = D * 0.25; yc = cy + D * 0.035
        pts = [(cx, yc - a), (cx + a * math.sin(math.radians(60)), yc + a / 2), (cx - a * math.sin(math.radians(60)), yc + a / 2)]
        d.line(pts + [pts[0], pts[1]], fill=ink, width=int(sw * 0.95), joint='curve')
    else:
        text_center(d, cx, cy + D * 0.02, symbol, D * 0.56, ink)
    return im

def plate(w, h, kind, label, outer_left):
    """A shoulder button (bumper: wide, one rounded outer corner) or trigger (tall) with its label."""
    im = Image.new('RGBA', (w, h), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    m = 1.2 * SS
    x0, y0, x1, y1 = m, m, w - m, h - m
    if kind == 'bumper':
        rr = (y1 - y0) * 0.28
        def shape(inset, fill):
            a0, b0, a1, b1 = x0 + inset, y0 + inset, x1 - inset, y1 - inset
            d.rounded_rectangle((a0, b0, a1, b1), radius=max(1, rr - inset * 0.5), fill=fill)
            big = (b1 - b0) * 0.85   # the outer top corner, rounder
            if outer_left:
                d.rectangle((a0, b0, a0 + big, b0 + big), fill=(0, 0, 0, 0))
                d.pieslice((a0, b0, a0 + 2 * big, b0 + 2 * big), 180, 270, fill=fill)
            else:
                d.rectangle((a1 - big, b0, a1, b0 + big), fill=(0, 0, 0, 0))
                d.pieslice((a1 - 2 * big, b0, a1, b0 + 2 * big), 270, 360, fill=fill)
        shape(0, EDGE); shape(0.9 * SS, RING_GREY); shape(2.6 * SS, FILL_GREY)
        text_center(d, (x0 + x1) / 2 + (0.06 if outer_left else -0.06) * (x1 - x0), (y0 + y1) / 2 + 0.06 * (y1 - y0), label,
                    (y1 - y0) * 0.5, INK_GREY)
    else:   # trigger: tall, rounded top
        def shape(inset, fill):
            a0, b0, a1, b1 = x0 + inset, y0 + inset, x1 - inset, y1 - inset
            rt = (a1 - a0) * 0.45
            d.rounded_rectangle((a0, b0, a1, b1), radius=max(1, (a1 - a0) * 0.2), fill=fill)
            d.rounded_rectangle((a0, b0, a1, b0 + 2 * rt), radius=max(1, rt), fill=fill)
        shape(0, EDGE); shape(0.9 * SS, RING_GREY); shape(2.6 * SS, FILL_GREY)
        size = (x1 - x0) * (0.5 if len(label) > 1 else 0.62)
        text_center(d, (x0 + x1) / 2, (y0 + y1) / 2 + 0.08 * (y1 - y0), label, size, INK_GREY)
    return im

def pill(w, h, sym):
    """Back / Start: a pill with its sign."""
    im = Image.new('RGBA', (w, h), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    m = 1.2 * SS
    x0, y0, x1, y1 = m, m, w - m, h - m
    for inset, fill in ((0, EDGE), (0.9 * SS, RING_GREY), (2.6 * SS, FILL_GREY)):
        d.rounded_rectangle((x0 + inset, y0 + inset, x1 - inset, y1 - inset), radius=(y1 - y0 - 2 * inset) / 2, fill=fill)
    cx, cy = w / 2, h / 2; H = y1 - y0; sw = H * 0.12
    if sym == 'options':      # three lines
        a = H * 0.3
        for k in (-1, 0, 1):
            d.line((cx - a, cy + k * H * 0.17, cx + a, cy + k * H * 0.17), fill=INK_GREY, width=int(sw))
    elif sym == 'touchpad':   # the touchpad: a wide rounded panel
        a, b = H * 0.46, H * 0.24
        d.rounded_rectangle((cx - a, cy - b, cx + a, cy + b), radius=b * 0.5, outline=INK_GREY, width=int(sw * 0.9))
    elif sym == 'plus':
        a = H * 0.27
        d.line((cx - a, cy, cx + a, cy), fill=INK_GREY, width=int(sw * 1.25))
        d.line((cx, cy - a, cx, cy + a), fill=INK_GREY, width=int(sw * 1.25))
    elif sym == 'minus':
        a = H * 0.27
        d.line((cx - a, cy, cx + a, cy), fill=INK_GREY, width=int(sw * 1.25))
    return im

def picture(style, code, w, h, swap):
    """The displayed (upright) picture for an Xbox glyph, w x h supersampled."""
    if code in FACE:
        at = FACE[code]
        if swap and at in ('bottom', 'right'): at = 'right' if at == 'bottom' else 'bottom'
        coloured = code < 0x610
        if style == 1:
            sym = PS_AT[at]
            return face(w, h, coloured, sym, PS_COLOUR[sym] if coloured else INK_GREY)
        return face(w, h, coloured, NIN_AT[at], NIN_INK if coloured else INK_GREY)
    names = {1: {0x604: 'L1', 0x605: 'R1', 0x606: 'L2', 0x607: 'R2'}, 2: {0x604: 'L', 0x605: 'R', 0x606: 'ZL', 0x607: 'ZR'}}
    if code in (0x604, 0x605): return plate(w, h, 'bumper', names[style][code], code == 0x604)
    if code in (0x606, 0x607): return plate(w, h, 'trigger', names[style][code], code == 0x606)
    if code == 0x608: return pill(w, h, 'touchpad' if style == 1 else 'minus')
    if code == 0x609: return pill(w, h, 'options' if style == 1 else 'plus')
    raise ValueError(hex(code))

def glyph(style, code, box, swap):
    l, t, r, b = box
    rot = l > r
    x0, x1 = (r, l) if rot else (l, r)
    x, y = int(math.floor(x0)), int(math.floor(t))
    w, h = int(math.ceil(x1)) - x, int(math.ceil(b)) - y
    dw, dh = (h, w) if rot else (w, h)          # as shown on screen
    im = picture(style, code, dw * SS, dh * SS, swap).resize((dw, dh), Image.LANCZOS)
    if rot: im = im.transpose(Image.ROTATE_270)  # kept a quarter turn clockwise in the font's picture
    return x, y, im

def main():
    out = sys.argv[1]; prev = sys.argv[2] if len(sys.argv) > 2 else None
    recs = []
    for fi, fname in enumerate(('text', 'title')):
        for style in (1, 2):
            for hexcode, box in BOXES[fname].items():
                code = int(hexcode, 16)
                swaps = (0, 1) if code in (0x601, 0x602, 0x61e, 0x61f) else (2,)
                for sw in swaps:
                    x, y, im = glyph(style, code, box, sw == 1)
                    recs.append((style, sw, fi, code, x, y, im))
    with open(out, 'wb') as f:
        f.write(b'ASMRBTN1' + struct.pack('<I', len(recs)))
        for style, sw, fi, code, x, y, im in recs:
            f.write(struct.pack('<BBBBHHHHH', style, sw, fi, 0, code, x, y, im.size[0], im.size[1]))
            f.write(im.tobytes())
    print(out, len(recs), os.path.getsize(out))
    if prev:   # pictures to look at: each style's glyphs as shown, on the game's dark grey
        os.makedirs(prev, exist_ok=True)
        for style in (1, 2):
            for sw in (0, 1):
                tiles = [im.transpose(Image.ROTATE_90) if BOXES[('text', 'title')[fi]][hex(code)][0] > BOXES[('text', 'title')[fi]][hex(code)][2] else im
                         for s, w_, fi, code, x, y, im in recs if s == style and w_ in (sw, 2) and fi == 0]
                W = sum(t.size[0] * 2 + 8 for t in tiles); H = max(t.size[1] * 2 for t in tiles)
                sheet = Image.new('RGBA', (W, H + 8), (70, 70, 70, 255)); xx = 4
                for t in tiles:
                    sheet.alpha_composite(t.resize((t.size[0] * 2, t.size[1] * 2), Image.LANCZOS), (xx, 4)); xx += t.size[0] * 2 + 8
                sheet.save(os.path.join(prev, 'style%d_swap%d.png' % (style, sw)))

main()
