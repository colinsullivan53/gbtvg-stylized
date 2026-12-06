#!/usr/bin/env python3
# make_prompts.py: draw the PC button-prompt icon sets (km, xbox, ps) and preview atlases.
# SPDX-License-Identifier: GPL-3.0-or-later
"""Usage: make_prompts.py [OUTDIR]   (default: the folder of this script)"""
import os, sys
from PIL import Image, ImageDraw, ImageFont

H = 160            # icon height in the scale-8 atlas
SMALL = 32         # 1x reference size
SS = 4             # supersampling
FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'

INK = (24, 24, 24, 255)
CAP = (236, 236, 236, 255)
CAP_EDGE = (150, 150, 150, 255)
LIT = (255, 176, 40, 255)
PAD = (52, 52, 56, 255)
PAD_EDGE = (16, 16, 18, 255)
WHITE = (250, 250, 250, 255)
XBOX = {'A': (96, 176, 56, 255), 'B': (220, 60, 50, 255), 'X': (50, 120, 220, 255), 'Y': (240, 190, 30, 255)}
PS = {'cross': (120, 170, 240, 255), 'circle': (240, 90, 90, 255), 'square': (230, 140, 200, 255), 'triangle': (60, 210, 170, 255)}


def font(px):
    return ImageFont.truetype(FONT, int(px))


class Canvas:
    def __init__(self, w_units):
        self.w, self.h = int(w_units * H * SS), H * SS
        self.im = Image.new('RGBA', (self.w, self.h), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.im)

    def u(self, v):
        return v * self.h   # 1.0 = icon height

    def text(self, cx, cy, s, size, fill=INK, maxw=None):
        px = self.u(size)
        f = font(px)
        while maxw and self.d.textlength(s, font=f) > self.u(maxw) and px > 8:
            px *= 0.92
            f = font(px)
        self.d.text((self.u(cx), self.u(cy)), s, font=f, fill=fill, anchor='mm')

    def save(self, out, name):
        for size, sub in ((H, str(H)), (SMALL, str(SMALL))):
            w = max(1, round(self.w * size / self.h))
            os.makedirs(os.path.join(out, sub), exist_ok=True)
            self.im.resize((w, size), Image.LANCZOS).save(os.path.join(out, sub, name + '.png'))


def keycap(c, x0, y0, x1, y1, face=CAP):
    u = c.u
    r = u(0.16)
    c.d.rounded_rectangle((u(x0), u(y0), u(x1), u(y1)), r, fill=INK)
    c.d.rounded_rectangle((u(x0 + 0.04), u(y0 + 0.04), u(x1 - 0.04), u(y1 - 0.04)), r * 0.8, fill=CAP_EDGE)
    c.d.rounded_rectangle((u(x0 + 0.07), u(y0 + 0.06), u(x1 - 0.07), u(y1 - 0.16)), r * 0.7, fill=face)


def key_icon(label, wide=False, face=CAP):
    wu = 2.0 if wide else 1.0
    c = Canvas(wu)
    keycap(c, 0.06, 0.06, wu - 0.06, 0.94, face)
    size = 0.46 if len(label) == 1 else 0.34 if len(label) <= 3 else 0.28
    c.text(wu / 2, 0.45, label, size, maxw=wu - 0.36)
    return c


def arrow(c, cx, cy, dx, dy, s, fill=INK):
    # filled triangle pointing along (dx, dy)
    u = c.u
    px, py = -dy, dx
    tip = (u(cx + dx * s), u(cy + dy * s))
    a = (u(cx - dx * s * 0.6 + px * s * 0.8), u(cy - dy * s * 0.6 + py * s * 0.8))
    b = (u(cx - dx * s * 0.6 - px * s * 0.8), u(cy - dy * s * 0.6 - py * s * 0.8))
    c.d.polygon([tip, a, b], fill=fill)


def mouse_icon(part):
    c = Canvas(1.0)
    u = c.u
    box = (u(0.24), u(0.06), u(0.76), u(0.94))
    c.d.rounded_rectangle(box, u(0.24), fill=INK)
    c.d.rounded_rectangle((u(0.28), u(0.10), u(0.72), u(0.90)), u(0.21), fill=CAP)
    lit = {'left': (0.28, 0.10, 0.495, 0.44), 'right': (0.505, 0.10, 0.72, 0.44)}.get(part)
    if lit:
        c.d.rounded_rectangle(tuple(u(v) for v in lit), u(0.10), fill=LIT)
    c.d.line((u(0.5), u(0.10), u(0.5), u(0.44)), fill=INK, width=int(u(0.025)))
    c.d.line((u(0.28), u(0.44), u(0.72), u(0.44)), fill=INK, width=int(u(0.025)))
    wheel = LIT if part in ('middle', 'wheel_up', 'wheel_down') else CAP_EDGE
    c.d.rounded_rectangle((u(0.46), u(0.17), u(0.54), u(0.35)), u(0.04), fill=wheel, outline=INK, width=int(u(0.015)))
    if part in ('x1', 'x2'):
        y = 0.52 if part == 'x2' else 0.66
        c.d.rounded_rectangle((u(0.20), u(y), u(0.30), u(y + 0.11)), u(0.03), fill=LIT, outline=INK, width=int(u(0.015)))
    if part == 'wheel_up':
        arrow(c, 0.5, 0.60, 0, -1, 0.12)
    if part == 'wheel_down':
        arrow(c, 0.5, 0.66, 0, 1, 0.12)
    if part == 'move':
        for dx, dy, x, y in ((0, -1, 0.5, 0.02), (0, 1, 0.5, 0.98), (-1, 0, 0.10, 0.5), (1, 0, 0.90, 0.5)):
            arrow(c, x - dx * 0.06, y - dy * 0.06, dx, dy, 0.07, LIT)
    return c


def wasd(lit):
    c = Canvas(1.5)
    w = 0.47
    pos = {'W': (0.515, 0.0), 'A': (0.03, 0.5), 'S': (0.515, 0.5), 'D': (1.0, 0.5)}
    for k, (x, y) in pos.items():
        keycap(c, x, y + 0.02, x + w, y + 0.48, LIT if k == lit else CAP)
        c.text(x + w / 2, y + 0.22, k, 0.26)
    return c


def face(fill, edge=PAD_EDGE):
    c = Canvas(1.0)
    u = c.u
    c.d.ellipse((u(0.06), u(0.06), u(0.94), u(0.94)), fill=edge)
    c.d.ellipse((u(0.11), u(0.11), u(0.89), u(0.89)), fill=fill)
    return c


def xbox_face(letter):
    c = face(XBOX[letter])
    c.text(0.5, 0.5, letter, 0.52, fill=WHITE)
    return c


def ps_face(shape):
    c = face(PAD)
    u, col, w = c.u, PS[shape], int(c.u(0.075))
    if shape == 'cross':
        c.d.line((u(0.31), u(0.31), u(0.69), u(0.69)), fill=col, width=w)
        c.d.line((u(0.69), u(0.31), u(0.31), u(0.69)), fill=col, width=w)
    elif shape == 'circle':
        c.d.ellipse((u(0.29), u(0.29), u(0.71), u(0.71)), outline=col, width=w)
    elif shape == 'square':
        c.d.rectangle((u(0.31), u(0.31), u(0.69), u(0.69)), outline=col, width=w)
    else:
        c.d.polygon([(u(0.5), u(0.26)), (u(0.74), u(0.68)), (u(0.26), u(0.68))], outline=col, width=w)
    return c


def shoulder(label, trigger):
    # bumpers are wide flat pills, triggers are tall rounded tabs
    if trigger:
        c = Canvas(1.0)
        u = c.u
        c.d.rounded_rectangle((u(0.17), u(0.06), u(0.83), u(0.94)), u(0.30), fill=PAD_EDGE)
        c.d.rounded_rectangle((u(0.22), u(0.11), u(0.78), u(0.89)), u(0.26), fill=PAD)
        c.text(0.5, 0.52, label, 0.32, fill=WHITE, maxw=0.50)
    else:
        c = Canvas(1.5)
        u = c.u
        c.d.rounded_rectangle((u(0.06), u(0.20), u(1.44), u(0.80)), u(0.28), fill=PAD_EDGE)
        c.d.rounded_rectangle((u(0.11), u(0.25), u(1.39), u(0.75)), u(0.24), fill=PAD)
        c.text(0.75, 0.50, label, 0.34, fill=WHITE, maxw=1.1)
    return c


def stick(label, direction=None, click=False):
    c = Canvas(1.0)
    u = c.u
    c.d.ellipse((u(0.06), u(0.06), u(0.94), u(0.94)), fill=PAD_EDGE)
    c.d.ellipse((u(0.11), u(0.11), u(0.89), u(0.89)), fill=PAD)
    c.d.ellipse((u(0.24), u(0.24), u(0.76), u(0.76)), outline=(110, 110, 116, 255), width=int(u(0.03)))
    c.text(0.5, 0.5, label, 0.30 if len(label) < 2 else 0.24, fill=WHITE)
    dirs = {'up': (0, -1), 'down': (0, 1), 'left': (-1, 0), 'right': (1, 0)}
    if direction == 'move':
        for dx, dy in dirs.values():
            arrow(c, 0.5 + dx * 0.33, 0.5 + dy * 0.33, dx, dy, 0.08, LIT)
    elif direction:
        dx, dy = dirs[direction]
        arrow(c, 0.5 + dx * 0.33, 0.5 + dy * 0.33, dx, dy, 0.10, LIT)
    if click:
        c.d.ellipse((u(0.11), u(0.11), u(0.89), u(0.89)), outline=LIT, width=int(u(0.04)))
    return c


def dpad(lit=None):
    c = Canvas(1.0)
    u = c.u
    t, a, b = 0.22, 0.06, 0.94
    arms = {'up': (0.5 - t / 2 + 0.0, a, 0.5 + t / 2, 0.5), 'down': (0.5 - t / 2, 0.5, 0.5 + t / 2, b),
            'left': (a, 0.5 - t / 2, 0.5, 0.5 + t / 2), 'right': (0.5, 0.5 - t / 2, b, 0.5 + t / 2)}
    for box in ((0.5 - t / 2 - 0.04, a - 0.04, 0.5 + t / 2 + 0.04, b + 0.04), (a - 0.04, 0.5 - t / 2 - 0.04, b + 0.04, 0.5 + t / 2 + 0.04)):
        c.d.rounded_rectangle(tuple(u(v) for v in box), u(0.06), fill=PAD_EDGE)
    for k, box in arms.items():
        c.d.rounded_rectangle(tuple(u(v) for v in box), u(0.04), fill=LIT if k == lit else PAD)
    c.d.rectangle((u(0.5 - t / 2), u(0.5 - t / 2), u(0.5 + t / 2), u(0.5 + t / 2)), fill=PAD)
    return c


def small_button(kind):
    # Menu/View (xbox) and Options/Create (ps): small round buttons with a generic glyph
    c = Canvas(1.0)
    u = c.u
    c.d.ellipse((u(0.12), u(0.12), u(0.88), u(0.88)), fill=PAD_EDGE)
    c.d.ellipse((u(0.17), u(0.17), u(0.83), u(0.83)), fill=PAD)
    w = int(u(0.05))
    if kind in ('menu', 'options'):
        for y in (0.38, 0.5, 0.62):
            c.d.line((u(0.34), u(y), u(0.66), u(y)), fill=WHITE, width=w)
    elif kind == 'view':
        c.d.rectangle((u(0.30), u(0.32), u(0.56), u(0.54)), outline=WHITE, width=w)
        c.d.rectangle((u(0.44), u(0.46), u(0.70), u(0.68)), fill=PAD, outline=WHITE, width=w)
    elif kind == 'create':
        c.d.line((u(0.5), u(0.34), u(0.5), u(0.66)), fill=WHITE, width=w)
        arrow(c, 0.5, 0.36, 0, -1, 0.09, WHITE)
        for x in (0.36, 0.64):
            c.d.line((u(x), u(0.50), u(x), u(0.66)), fill=WHITE, width=w)
        c.d.line((u(0.36), u(0.66), u(0.64), u(0.66)), fill=WHITE, width=w)
    elif kind == 'touchpad':
        c = Canvas(1.5)
        u = c.u
        c.d.rounded_rectangle((u(0.08), u(0.20), u(1.42), u(0.80)), u(0.12), fill=PAD_EDGE)
        c.d.rounded_rectangle((u(0.13), u(0.25), u(1.37), u(0.75)), u(0.09), fill=PAD)
    return c


def revive():
    # generic six-arm star, our own shape
    import math
    c = Canvas(1.0)
    u = c.u
    for i in range(3):
        a = math.pi / 3 * i + math.pi / 2
        dx, dy = math.cos(a) * 0.40, math.sin(a) * 0.40
        c.d.line((u(0.5 - dx), u(0.5 - dy), u(0.5 + dx), u(0.5 + dy)), fill=(20, 40, 120, 255), width=int(u(0.22)))
    for i in range(3):
        a = math.pi / 3 * i + math.pi / 2
        dx, dy = math.cos(a) * 0.36, math.sin(a) * 0.36
        c.d.line((u(0.5 - dx), u(0.5 - dy), u(0.5 + dx), u(0.5 + dy)), fill=(70, 150, 255, 255), width=int(u(0.13)))
    return c


# km: every key the bindings file can name. Label, wide.
KEYS = {chr(k): (chr(k), False) for k in range(ord('A'), ord('Z') + 1)}
KEYS.update({str(d): (str(d), False) for d in range(10)})
KEYS.update({'F%d' % i: ('F%d' % i, False) for i in range(1, 13)})
KEYS.update({'KP%d' % i: ('Num%d' % i, True) for i in range(10)})
KEYS.update({
    'SPACE': ('Space', True), 'ENTER': ('Enter', True), 'ESCAPE': ('Esc', False), 'TAB': ('Tab', True),
    'BACKSPACE': ('Bksp', True), 'LSHIFT': ('Shift', True), 'RSHIFT': ('RShift', True), 'LCTRL': ('Ctrl', True),
    'RCTRL': ('RCtrl', True), 'LALT': ('Alt', True), 'RALT': ('RAlt', True), 'CAPSLOCK': ('Caps', True),
    'INSERT': ('Ins', False), 'DELETE': ('Del', False), 'HOME': ('Home', True), 'END': ('End', False),
    'PGUP': ('PgUp', True), 'PGDN': ('PgDn', True), 'GRAVE': ('`', False), 'MINUS': ('-', False),
    'EQUALS': ('=', False), 'LBRACKET': ('[', False), 'RBRACKET': (']', False), 'SEMICOLON': (';', False),
    'APOSTROPHE': ("'", False), 'COMMA': (',', False), 'PERIOD': ('.', False), 'SLASH': ('/', False),
    'BACKSLASH': ('\\', False),
})


def arrow_key(d):
    c = key_icon('')
    v = {'UP': (0, -1), 'DOWN': (0, 1), 'LEFT': (-1, 0), 'RIGHT': (1, 0)}[d]
    arrow(c, 0.5, 0.45, v[0], v[1], 0.17)
    return c


def build_km(out):
    names = {}
    for k, (label, wide) in KEYS.items():
        names['key_' + k.lower()] = key_icon(label, wide)
    for d in ('UP', 'DOWN', 'LEFT', 'RIGHT'):
        names['key_' + d.lower()] = arrow_key(d)
    for part in ('left', 'right', 'middle', 'x1', 'x2', 'wheel_up', 'wheel_down', 'move'):
        names['mouse_' + part] = mouse_icon(part)
    for tag, lit in (('', None), ('_up', 'W'), ('_right', 'D'), ('_down', 'S'), ('_left', 'A')):
        names['move_wasd' + tag] = wasd(lit)
    return names


def build_pad(style):
    n = {}
    if style == 'xbox':
        for l in 'ABXY':
            n['face_' + l.lower()] = xbox_face(l)
        sh = {'lb': ('LB', 0), 'rb': ('RB', 0), 'lt': ('LT', 1), 'rt': ('RT', 1)}
        sticks = (('ls', 'L'), ('rs', 'R'))
        small = {'start': 'menu', 'back': 'view'}
    else:
        for s, k in (('cross', 'a'), ('circle', 'b'), ('square', 'x'), ('triangle', 'y')):
            n['face_' + k] = ps_face(s)
        sh = {'lb': ('L1', 0), 'rb': ('R1', 0), 'lt': ('L2', 1), 'rt': ('R2', 1)}
        sticks = (('ls', 'L'), ('rs', 'R'))
        small = {'start': 'options', 'back': 'create', 'touchpad': 'touchpad'}
    for k, (label, trig) in sh.items():
        n[k] = shoulder(label, trig)
    for k, label in sticks:
        n[k] = stick(label)
        n[k + '_move'] = stick(label, 'move')
        for d in ('up', 'right', 'down', 'left'):
            n['%s_%s' % (k, d)] = stick(label, d)
        n[k + '_click'] = stick(label + '3' if style == 'ps' else label + 'S', click=True)
    n['dpad'] = dpad()
    for d in ('up', 'right', 'down', 'left'):
        n['dpad_' + d] = dpad(d)
    for k, kind in small.items():
        n[k] = small_button(kind)
    return n


# Atlas slots (doc 05_button_prompts.md, section 6). Units of the 256 x 256 guest UV space.
SLOTS = ['ok', 'cancel', 'interact', 'heal', 'pickup_trap', 'scan', 'fire', 'fire2', 'torpedo', 'goggles',
         'deploy_trap', 'trap_throw', 'camera_lock', 'pause', 'field_guide', 'next_pane', 'prev_pane',
         'weapon_left', 'weapon_right', 'weapon_up', 'weapon_down', 'aim', 'slam', 'shake', 'move',
         'ghost_special1', 'ghost_special2', 'ghost_strafe', 'wrangle', 'revive', 'home', 'trap_action',
         'move_up', 'move_right', 'move_down', 'move_left', 'move_pushed', 'reserved']

DEFAULT = {
    'km': {'ok': 'key_enter', 'cancel': 'key_backspace', 'interact': 'key_e', 'heal': 'key_e', 'pickup_trap': 'key_e',
           'scan': 'mouse_right', 'fire': 'mouse_left', 'fire2': 'mouse_right', 'torpedo': 'mouse_right',
           'goggles': 'mouse_left', 'deploy_trap': 'key_lshift', 'trap_throw': 'key_f', 'camera_lock': 'key_space',
           'pause': 'key_escape', 'field_guide': 'key_tab', 'next_pane': 'key_n', 'prev_pane': 'key_m',
           'weapon_left': 'key_2', 'weapon_right': 'key_3', 'weapon_up': 'key_4', 'weapon_down': 'key_1',
           'aim': 'mouse_move', 'slam': 'mouse_middle', 'shake': 'key_r', 'move': 'move_wasd',
           'ghost_special1': 'mouse_left', 'ghost_special2': 'mouse_right', 'ghost_strafe': 'key_lshift',
           'wrangle': 'mouse_left', 'revive': None, 'home': None, 'trap_action': 'mouse_right',
           'move_up': 'move_wasd_up', 'move_right': 'move_wasd_right', 'move_down': 'move_wasd_down',
           'move_left': 'move_wasd_left', 'move_pushed': 'key_lctrl', 'reserved': None},
    'pad': {'ok': 'face_a', 'cancel': 'face_b', 'interact': 'face_a', 'heal': 'face_a', 'pickup_trap': 'face_a',
            'scan': 'lt', 'fire': 'rt', 'fire2': 'lt', 'torpedo': 'lt', 'goggles': 'rt', 'deploy_trap': 'rb',
            'trap_throw': 'rb', 'camera_lock': 'lb', 'pause': 'start', 'field_guide': 'back', 'next_pane': 'face_y',
            'prev_pane': 'ls_click', 'weapon_left': 'dpad_left', 'weapon_right': 'dpad_right', 'weapon_up': 'dpad_up',
            'weapon_down': 'dpad_down', 'aim': 'rs_move', 'slam': 'rs_click', 'shake': 'face_x', 'move': 'ls_move',
            'ghost_special1': 'rt', 'ghost_special2': 'face_a', 'ghost_strafe': 'rb', 'wrangle': 'rt',
            'revive': None, 'home': None, 'trap_action': 'lt', 'move_up': 'ls_up', 'move_right': 'ls_right',
            'move_down': 'ls_down', 'move_left': 'ls_left', 'move_pushed': 'ls_click', 'reserved': None},
}


def slot_rects():
    # 12 rows of 21 units; each row holds 4 slots of (square 20 + gap 1, wide 40 + gap 1)
    rects = {}
    for i, s in enumerate(SLOTS):
        row, col = divmod(i, 4)
        x, y = col * 62, row * 21
        rects[s] = ((x, y, x + 20, y + 20), (x + 21, y, x + 61, y + 20))
    return rects


def preview(icons, mapping, revive_icon, path, scale=8):
    im = Image.new('RGBA', (256 * scale, 256 * scale), (0, 0, 0, 0))
    for s, (sq, wd) in slot_rects().items():
        name = mapping.get(s)
        src = revive_icon if s == 'revive' else icons.get(name) if name else None
        if src is None:
            continue
        for x0, y0, x1, y1 in (sq, wd):
            bw, bh = (x1 - x0) * scale, (y1 - y0) * scale
            w, h = src.im.size
            k = min(bw / w, bh / h)
            pic = src.im.resize((max(1, int(w * k)), max(1, int(h * k))), Image.LANCZOS)
            im.alpha_composite(pic, (x0 * scale + (bw - pic.width) // 2, y0 * scale + (bh - pic.height) // 2))
    im.save(path)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))
    common = {'revive': revive()}
    for name, c in common.items():
        c.save(os.path.join(out, 'common'), name)
    sets = {'km': build_km(out), 'xbox': build_pad('xbox'), 'ps': build_pad('ps')}
    for set_name, icons in sets.items():
        for name, c in icons.items():
            c.save(os.path.join(out, set_name), name)
        preview(icons, DEFAULT['km' if set_name == 'km' else 'pad'], common['revive'],
                os.path.join(out, 'atlas_preview_%s.png' % set_name))
    print('icons:', {k: len(v) for k, v in sets.items()}, 'common:', len(common))


if __name__ == '__main__':
    main()
