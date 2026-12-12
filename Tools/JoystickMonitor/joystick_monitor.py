#!/usr/bin/env python3
"""JoystickMonitor - small pygame GUI that lists joysticks and shows the
selected one's live state (axes, buttons, hat/d-pad).

Built to check the ESP32-S3 C64 joystick+key firmware: the ESP enumerates as
a gamepad with 2 axes (X/Y), 1 button (fire) and 1 hat (directions).

Usage:  python3 joystick_monitor.py
Controls: LEFT/RIGHT or click a device in the list to switch joystick,
          R rescan, ESC quit.
"""
import pygame

WIDTH, HEIGHT = 640, 580
FPS = 60
BG = (11, 14, 20)        # window background (outer bezel)
CARD = (20, 26, 38)      # card fill
CARD_EDGE = (42, 52, 70) # card border
FG = (223, 230, 240)
DIM = (139, 150, 168)
ACC = (53, 208, 127)     # accent / pressed
CELL_OFF = (13, 17, 25)
PRESS = ACC

pygame.init()
pygame.display.set_caption("JoystickMonitor")
screen = pygame.display.set_mode((WIDTH, HEIGHT))
clock = pygame.time.Clock()
font = pygame.font.SysFont("monospace", 16)
big = pygame.font.SysFont("monospace", 20, bold=True)

joysticks = {}   # index -> pygame.joystick.Joystick
selected = None  # index
last_event = "-"  # last raw joystick event, for debugging
list_top = 0      # y of first device row (for click selection)

# layout
MARGIN = 10
PANEL = (MARGIN, MARGIN, WIDTH - 2 * MARGIN, HEIGHT - 2 * MARGIN)
TITLE_CARD = (16, 16, WIDTH - 32, 44)
DEV_CARD = (16, 68, WIDTH - 32, 66)
DEV_LIST_TOP = 96
STATUS_CARD = (16, 142, WIDTH - 32, HEIGHT - 158)


def rescan():
    global selected
    pygame.joystick.quit()
    pygame.joystick.init()
    joysticks.clear()
    for i in range(pygame.joystick.get_count()):
        j = pygame.joystick.Joystick(i)  # auto-initialized in pygame >= 2.4
        joysticks[i] = j
    if selected not in joysticks:
        # prefer the ESP32 if present, else the first device
        selected = next((i for i, j in sorted(joysticks.items())
                         if "espressif" in j.get_name().lower() or "esp32" in j.get_name().lower()),
                        next(iter(joysticks), None))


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
    return x0, y0, w, h  # matrix bounds, for placing fire/xy below


def draw_fire(x, y, w, pressed, h=28):
    pygame.draw.rect(screen, ACC if pressed else CELL_OFF, (x, y, w, h), border_radius=8)
    pygame.draw.rect(screen, ACC if pressed else CARD_EDGE, (x, y, w, h), 1, border_radius=8)
    label = font.render("FIRE" + ("  PRESSED" if pressed else ""), True, ACC if pressed else DIM)
    screen.blit(label, (x + (w - label.get_width()) // 2, y + (h - label.get_height()) // 2))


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
    text("X %+.2f  Y %+.2f" % (ax, ay), x0, y0 + size + 6, DIM)


def handle_event(ev):
    global selected, last_event, list_top
    if ev.type == pygame.QUIT:
        return False
    elif ev.type == pygame.KEYDOWN:
        if ev.key == pygame.K_ESCAPE:
            return False
        elif ev.key == pygame.K_r:
            rescan()
        elif ev.key in (pygame.K_LEFT, pygame.K_RIGHT) and joysticks:
            keys = sorted(joysticks)
            i = keys.index(selected) if selected in keys else 0
            i = (i + (1 if ev.key == pygame.K_RIGHT else -1)) % len(keys)
            selected = keys[i]
    elif ev.type == pygame.JOYDEVICEADDED:
        rescan()
    elif ev.type == pygame.JOYDEVICEREMOVED:
        rescan()
    elif ev.type in (pygame.JOYAXISMOTION, pygame.JOYBUTTONDOWN,
                     pygame.JOYBUTTONUP, pygame.JOYHATMOTION):
        try:
            if ev.type == pygame.JOYAXISMOTION:
                last_event = "axis%d = %+.2f" % (ev.axis, ev.value)
            elif ev.type in (pygame.JOYBUTTONDOWN, pygame.JOYBUTTONUP):
                last_event = "button%d %s" % (ev.button, "down" if ev.type == pygame.JOYBUTTONDOWN else "up")
            else:
                last_event = "hat%d = %s" % (ev.hat, ev.value)
            print("[%s] %s" % (getattr(ev, "which", "?"), last_event), flush=True)
        except Exception:
            pass  # never let one bad event kill the loop
    elif ev.type == pygame.MOUSEBUTTONDOWN and ev.button == 1:
        idx = (ev.pos[1] - list_top) // 22
        if idx in joysticks:
            selected = idx
    return True


def main():
    global selected, list_top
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

        screen.fill(BG)
        # outer rounded bezel around the whole window
        pygame.draw.rect(screen, CARD, PANEL, border_radius=16)
        pygame.draw.rect(screen, CARD_EDGE, PANEL, 2, border_radius=16)

        # full-width title card
        card(TITLE_CARD)
        text("JoystickMonitor", TITLE_CARD[0] + 12, TITLE_CARD[1] + 10, ACC, big)
        hint = "R: rescan  ESC: quit"
        r = font.render(hint, True, DIM)
        screen.blit(r, (TITLE_CARD[0] + TITLE_CARD[2] - r.get_width() - 12,
                        TITLE_CARD[1] + TITLE_CARD[3] // 2 - r.get_height() // 2))

        # full-width device selection card
        card(DEV_CARD, "DEVICE")
        list_top = DEV_LIST_TOP
        if not joysticks:
            text("no joystick found - plug one in (ESP32 on USB)", DEV_CARD[0] + 12, list_top, DIM)
        else:
            y = list_top
            for i in sorted(joysticks):
                j = joysticks[i]
                mark = ">>" if i == selected else "  "
                col = ACC if i == selected else FG
                text("%s [%d] %s" % (mark, i, j.get_name()[:56]), DEV_CARD[0] + 12, y, col)
                y += 22

        # full-width joystick status card
        card(STATUS_CARD, "JOYSTICK STATUS")
        j = joysticks.get(selected)
        if j:
            text("%s  (ax %d btn %d hat %d)"
                 % (j.get_name()[:44], j.get_numaxes(), j.get_numbuttons(), j.get_numhats()),
                 STATUS_CARD[0] + 12, STATUS_CARD[1] + 26, ACC)
            # centered 3x3 state matrix
            cx = STATUS_CARD[0] + STATUS_CARD[2] // 2
            mx, my, mw, mh = draw_hat_grid(cx, STATUS_CARD[1] + 134, j.get_hat(0))
            # fire bar: full width of the matrix, directly under it
            fire_y = my + mh + 10
            draw_fire(mx, fire_y, mw, j.get_button(0) if j.get_numbuttons() else False)
            # analog XY pad centered under the fire bar
            ax = j.get_axis(0) if j.get_numaxes() > 0 else 0.0
            ay = j.get_axis(1) if j.get_numaxes() > 1 else 0.0
            draw_xy(cx, fire_y + 28 + 10 + 60, ax, ay)
        text("last event: " + last_event, STATUS_CARD[0] + 12, STATUS_CARD[1] + STATUS_CARD[3] - 24, DIM)
        pygame.display.flip()
        clock.tick(FPS)
    pygame.quit()


if __name__ == "__main__":
    main()
