#!/usr/bin/env python3
"""JoystickMonitor - small pygame GUI that lists joysticks and shows live
state (axes, buttons, hat/d-pad) of every device, plus a detail view of the
selected one.

Built to check the ESP32-S3 firmware, which enumerates as TWO joysticks with
the same USB name:
  js "PSX pad"   - report 2: 4 axes (L-stick X/Y, R-stick Z/Rz), 1 hat
                   (PS2 d-pad), 16 buttons (btn0 = C64 fire mirror,
                   btn1..10 = cross/circle/square/triangle/L1/R1/L2/R2/
                   select/start, btn11 = analog, btn12/13 = L3/R3,
                   btn14 = key switch mirror)
  js "C64 stick" - report 3: 2 axes (X/Y), 1 hat (C64 directions), 1 button
                   (fire)

Usage:  python3 joystick_monitor.py
Controls: LEFT/RIGHT/UP/DOWN or click a device row to switch the detail view,
          R rescan, ESC quit. Console/on-screen event log follows the selection
          (only the selected joystick is logged).
"""
import os
import time
from collections import deque

import pygame

# deliver joystick events even when the window is not focused (SDL default
# drops them otherwise, which made the monitor freeze on focus loss)
os.environ.setdefault("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")

WIDTH, HEIGHT = 640, 700
FPS = 60
BG = (11, 14, 20)        # window background (outer bezel)
CARD = (20, 26, 38)      # card fill
CARD_EDGE = (42, 52, 70) # card border
FG = (223, 230, 240)
DIM = (139, 150, 168)
ACC = (53, 208, 127)     # accent / pressed
CELL_OFF = (13, 17, 25)
ERR = (255, 90, 90)

pygame.init()
pygame.joystick.init()
pygame.display.set_caption("JoystickMonitor")
screen = pygame.display.set_mode((WIDTH, HEIGHT))
clock = pygame.time.Clock()
font = pygame.font.SysFont("monospace", 16)
big = pygame.font.SysFont("monospace", 20, bold=True)

joysticks = {}     # index -> pygame.joystick.Joystick
selected = None    # index shown in the detail card
last_event = "-"   # last raw joystick event text (any device)
list_top = 0       # y of first device row (for click selection)
event_log = deque(maxlen=6)          # recent events, shown on screen too
last_ev_at = {}    # index -> time of last event (for row flash)
print_times = deque(maxlen=240)      # stdout print rate limiter (anti-hang)

# layout (device card height depends on device count; computed in main)
MARGIN = 10
PANEL = (MARGIN, MARGIN, WIDTH - 2 * MARGIN, HEIGHT - 2 * MARGIN)
TITLE_CARD = (16, 16, WIDTH - 32, 44)
DEV_CARD_TOP = 68
DEV_LIST_TOP = 96


def dev_kind(j):
    """Both ESP interfaces share one USB name; tell them apart by caps."""
    b = j.get_numbuttons()
    if b >= 16:
        return "PSX pad"
    if b >= 1:
        return "C64 stick"
    return "generic"


def rescan():
    """Re-enumerate WITHOUT quitting the joystick subsystem: quit()/init()
    inside the event loop can wedge SDL. New devices get Joystick objects,
    removed indices are dropped."""
    global selected
    pygame.joystick.init()
    n = pygame.joystick.get_count()
    for i in list(joysticks):
        if i >= n:
            del joysticks[i]
            last_ev_at.pop(i, None)
    for i in range(n):
        if i not in joysticks:
            joysticks[i] = pygame.joystick.Joystick(i)
    if selected not in joysticks:
        # prefer the ESP32 if present, else the first device
        selected = next((i for i, j in sorted(joysticks.items())
                         if "espressif" in j.get_name().lower() or "esp32" in j.get_name().lower()),
                        next(iter(joysticks), None))


def index_of(ev):
    """Map a joystick event back to our device index. pygame-ce exposes the
    device as ev.joy / ev.instance_id; ev.which is None on some builds."""
    for attr in ("joy", "instance_id", "which"):
        w = getattr(ev, attr, None)
        if w is None:
            continue
        for i, j in joysticks.items():
            try:
                if j.get_instance_id() == w:
                    return i
            except Exception:
                pass
        if w in joysticks:
            return w
    return None


def log_event(idx, s):
    """Record an event for the GUI and stdout, with a rate limiter so a
    blocked/undrained console pipe can never hang the UI loop."""
    global last_event
    last_event = s
    event_log.append("[%s] %s" % (idx if idx is not None else "?", s))
    if idx is not None:
        last_ev_at[idx] = time.monotonic()
    now = time.monotonic()
    while print_times and now - print_times[0] > 1.0:
        print_times.popleft()
    if len(print_times) < 120:  # max ~120 lines/sec to stdout
        print_times.append(now)
        try:
            print("[%s] %s" % (idx if idx is not None else "?", s), flush=True)
        except Exception:
            pass


def text(s, x, y, color=FG, f=font):
    screen.blit(f.render(s, True, color), (x, y))


def card(rect, title=None):
    pygame.draw.rect(screen, CARD, rect, border_radius=10)
    pygame.draw.rect(screen, CARD_EDGE, rect, 1, border_radius=10)
    if title:
        text(title, rect[0] + 12, rect[1] + 8, DIM)


# 3x3 matrix: (col, row) -> label; hat tuple (x,y), y=+1 means UP
CELLS = {(1, 0): "UP", (0, 1): "LEFT", (2, 1): "RIGHT", (1, 2): "DOWN",
         (0, 0): "UL", (2, 0): "UR", (0, 2): "DL", (2, 2): "DR", (1, 1): "MID"}
HAT_NAMES = {(0, 1): "UP", (1, 1): "UR", (1, 0): "RT", (1, -1): "DR",
             (0, -1): "DN", (-1, -1): "DL", (-1, 0): "LT", (-1, 1): "UL",
             (0, 0): "--"}


def draw_hat_grid(cx, cy, hat, cw=64, ch=40, gap=8):
    """Centered 3x3 matrix of equal rounded cells; MID lights when neutral."""
    neutral = not (hat and (hat[0] or hat[1]))
    # hat tuple (x, y): x=-1/0/1 left..right, y=+1 is up -> (col,row), row 0 at top
    on = None if neutral else (1 + hat[0], 1 - hat[1])
    w = 3 * cw + 2 * gap
    h = 3 * ch + 2 * gap
    x0 = cx - w // 2
    y0 = cy - h // 2
    for (col, row), name in CELLS.items():
        x = x0 + col * (cw + gap)
        y = y0 + row * (ch + gap)
        active = (on is not None and (col, row) == on) or (on is None and name == "MID")
        pygame.draw.rect(screen, ACC if active else CELL_OFF, (x, y, cw, ch), border_radius=8)
        pygame.draw.rect(screen, ACC if active else CARD_EDGE, (x, y, cw, ch), 1, border_radius=8)
        label = font.render(name, True, ACC if active else DIM)
        screen.blit(label, (x + (cw - label.get_width()) // 2, y + (ch - label.get_height()) // 2))
    return x0, y0, w, h  # matrix bounds, for placing buttons/xy below


# button names on the ESP's gamepad reports: 0 = fire, 1..10 = PS2 pad,
# 11 = analog, 12/13 = L3/R3, 14 = key mirror
BTN_NAMES = ["FIRE", "X", "O", "SQ", "TR", "L1", "R1", "L2", "R2", "SEL", "START",
             "ANALOG", "L3", "R3", "KEY"]


def btn_label(b):
    return BTN_NAMES[b] if b < len(BTN_NAMES) else "btn%d" % b


def draw_buttons(cx, y, n, get_btn, per_row=6, cw=88, ch=30, gap=8):
    """Grid of named rounded button cells, centered; returns bottom y."""
    rows = (n + per_row - 1) // per_row
    w = min(n, per_row) * cw + (min(n, per_row) - 1) * gap
    x0 = cx - w // 2
    for b in range(n):
        col = b % per_row
        row = b // per_row
        x = x0 + col * (cw + gap)
        yy = y + row * (ch + gap)
        pressed = get_btn(b)
        pygame.draw.rect(screen, ACC if pressed else CELL_OFF, (x, yy, cw, ch), border_radius=8)
        pygame.draw.rect(screen, ACC if pressed else CARD_EDGE, (x, yy, cw, ch), 1, border_radius=8)
        label = font.render(btn_label(b), True, ACC if pressed else DIM)
        screen.blit(label, (x + (cw - label.get_width()) // 2, yy + (ch - label.get_height()) // 2))
    return y + rows * ch + (rows - 1) * gap


def draw_xy(cx, cy, ax, ay, size=120):
    """Centered analog XY pad; ax/ay in -1..1, ay=-1 is up."""
    x0, y0 = cx - size // 2, cy - size // 2
    pygame.draw.rect(screen, CELL_OFF, (x0, y0, size, size), border_radius=10)
    pygame.draw.rect(screen, CARD_EDGE, (x0, y0, size, size), 1, border_radius=10)
    pygame.draw.line(screen, CARD_EDGE, (cx, y0 + 4), (cx, y0 + size - 4))
    pygame.draw.line(screen, CARD_EDGE, (x0 + 4, cy), (x0 + size - 4, cy))
    dx = x0 + int((ax + 1) / 2 * (size - 12)) + 6
    dy = y0 + int((ay + 1) / 2 * (size - 12)) + 6
    pygame.draw.circle(screen, ACC, (dx, dy), 6)
    lab = font.render("X %+.2f  Y %+.2f" % (ax, ay), True, DIM)
    screen.blit(lab, (cx - lab.get_width() // 2, y0 + size + 6))


def dev_summary(j):
    """One-line live state for the device list row."""
    na, nb, nh = j.get_numaxes(), j.get_numbuttons(), j.get_numhats()
    hat = HAT_NAMES.get(tuple(j.get_hat(0)) if nh else (0, 0), "--")
    pressed = [b for b in range(nb) if j.get_button(b)]
    names = ",".join(btn_label(b) for b in pressed[:5])
    if len(pressed) > 5:
        names += ",.."
    ax = ""
    if na >= 2:
        ax = " X%+.2f Y%+.2f" % (j.get_axis(0), j.get_axis(1))
    elif na == 1:
        ax = " X%+.2f" % j.get_axis(0)
    return "%s btn%d%s%s" % (hat, len(pressed), ("(" + names + ")") if names else "", ax)


def handle_event(ev):
    global selected, list_top
    if ev.type == pygame.QUIT:
        return False
    elif ev.type == pygame.KEYDOWN:
        if ev.key == pygame.K_ESCAPE:
            return False
        elif ev.key == pygame.K_r:
            rescan()
        elif ev.key in (pygame.K_LEFT, pygame.K_RIGHT, pygame.K_UP, pygame.K_DOWN) and joysticks:
            keys = sorted(joysticks)
            i = keys.index(selected) if selected in keys else 0
            step = 1 if ev.key in (pygame.K_RIGHT, pygame.K_DOWN) else -1
            selected = keys[(i + step) % len(keys)]
            print("selected [%d] %s (%s)" % (selected, joysticks[selected].get_name()[:40],
                                              dev_kind(joysticks[selected])), flush=True)
    elif ev.type in (pygame.JOYDEVICEADDED, pygame.JOYDEVICEREMOVED):
        rescan()
    elif ev.type in (pygame.JOYAXISMOTION, pygame.JOYBUTTONDOWN,
                     pygame.JOYBUTTONUP, pygame.JOYHATMOTION):
        idx = index_of(ev)
        try:
            if ev.type == pygame.JOYAXISMOTION:
                s = "axis%d = %+.2f" % (ev.axis, ev.value)
            elif ev.type in (pygame.JOYBUTTONDOWN, pygame.JOYBUTTONUP):
                s = "button%d %s" % (ev.button, "down" if ev.type == pygame.JOYBUTTONDOWN else "up")
            else:
                s = "hat%d = %s" % (ev.hat, ev.value)
            if idx is None or idx == selected:
                log_event(idx, s)  # log only the selected joystick
            elif idx is not None:
                last_ev_at[idx] = time.monotonic()  # still flash its row
        except Exception:
            pass  # never let one bad event kill the loop
    elif ev.type == pygame.MOUSEBUTTONDOWN and ev.button == 1:
        idx = (ev.pos[1] - list_top) // 22
        if idx in joysticks:
            selected = idx
            print("selected [%d] %s (%s)" % (selected, joysticks[selected].get_name()[:40],
                                              dev_kind(joysticks[selected])), flush=True)
    return True


def draw():
    screen.fill(BG)
    pygame.draw.rect(screen, CARD, PANEL, border_radius=16)
    pygame.draw.rect(screen, CARD_EDGE, PANEL, 2, border_radius=16)

    # title card
    card(TITLE_CARD)
    text("JoystickMonitor", TITLE_CARD[0] + 12, TITLE_CARD[1] + 10, ACC, big)
    hint = "arrows/click: select  R: rescan  ESC: quit"
    r = font.render(hint, True, DIM)
    screen.blit(r, (TITLE_CARD[0] + TITLE_CARD[2] - r.get_width() - 12,
                    TITLE_CARD[1] + TITLE_CARD[3] // 2 - r.get_height() // 2))

    # device card: height fits all rows
    ndev = len(joysticks)
    dev_h = 28 + max(ndev, 1) * 22 + 6
    dev_card = (16, DEV_CARD_TOP, WIDTH - 32, dev_h)
    status_top = DEV_CARD_TOP + dev_h + 8
    status_card = (16, status_top, WIDTH - 32, HEIGHT - 10 - status_top)
    card(dev_card, "DEVICE (live)")
    list_top = DEV_LIST_TOP
    now = time.monotonic()
    if not joysticks:
        text("no joystick found - plug one in (ESP32 on USB)", dev_card[0] + 12, list_top, DIM)
    else:
        y = list_top
        for i in sorted(joysticks):
            j = joysticks[i]
            mark = ">>" if i == selected else "  "
            fresh = now - last_ev_at.get(i, -9) < 0.5
            col = ACC if (i == selected or fresh) else FG
            text("%s [%d] %s (%s)" % (mark, i, j.get_name()[:36], dev_kind(j)),
                 dev_card[0] + 12, y, col)
            # live summary on the right half of the row
            s = dev_summary(j)
            rs = font.render(s, True, ACC if fresh else DIM)
            screen.blit(rs, (dev_card[0] + dev_card[2] - rs.get_width() - 12, y))
            y += 22

    # detail card for the selected device
    card(status_card, "JOYSTICK STATUS")
    j = joysticks.get(selected)
    if j:
        text("%s [%d] %s  (ax %d btn %d hat %d)"
             % (j.get_name()[:30], selected, dev_kind(j),
                j.get_numaxes(), j.get_numbuttons(), j.get_numhats()),
             status_card[0] + 12, status_card[1] + 26, ACC)
        cx = status_card[0] + status_card[2] // 2
        mx, my, mw, mh = draw_hat_grid(cx, status_card[1] + 130, j.get_hat(0))
        btn_y = my + mh + 10
        btn_bottom = draw_buttons(cx, btn_y, j.get_numbuttons(), j.get_button)
        ypad = btn_bottom + 10
        na = j.get_numaxes()
        lx = j.get_axis(0) if na > 0 else 0.0
        ly = j.get_axis(1) if na > 1 else 0.0
        rx = j.get_axis(2) if na > 2 else 0.0
        ry = j.get_axis(3) if na > 3 else 0.0
        draw_xy(cx - 65, ypad + 55, lx, ly, size=110)
        text("L", cx - 65, ypad - 2, DIM)
        draw_xy(cx + 65, ypad + 55, rx, ry, size=110)
        text("R", cx + 65, ypad - 2, DIM)
    # on-screen event log + last event
    ly = status_card[1] + status_card[3] - 24 - 6 * 18
    for line in event_log:
        text(line, status_card[0] + 12, ly, DIM)
        ly += 18
    text("last event: " + last_event, status_card[0] + 12, status_card[1] + status_card[3] - 24, ACC)


def main():
    global list_top
    rescan()
    running = True
    while running:
        try:
            for ev in pygame.event.get():
                if not handle_event(ev):
                    running = False
        except Exception:
            pass  # keep the UI alive no matter what the event queue throws
        pygame.event.pump()
        try:
            draw()
        except Exception as e:
            screen.fill(BG)
            text("draw error: %r" % (e,), 16, 70, ERR, big)
        pygame.display.flip()
        clock.tick(FPS)
    pygame.quit()


if __name__ == "__main__":
    main()
