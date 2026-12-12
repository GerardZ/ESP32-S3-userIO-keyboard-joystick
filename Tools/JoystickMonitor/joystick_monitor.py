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

WIDTH, HEIGHT = 640, 480
FPS = 60
BG = (11, 14, 20)
FG = (223, 230, 240)
DIM = (139, 150, 168)
ACC = (53, 208, 127)
PRESS = (53, 208, 127)

pygame.init()
pygame.display.set_caption("JoystickMonitor")
screen = pygame.display.set_mode((WIDTH, HEIGHT))
clock = pygame.time.Clock()
font = pygame.font.SysFont("monospace", 16)
big = pygame.font.SysFont("monospace", 20, bold=True)

joysticks = {}   # index -> pygame.joystick.Joystick
selected = None  # index
last_event = "-"  # last raw joystick event, for debugging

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


def draw_bar(x, y, w, label, value, vmin=-1.0, vmax=1.0):
    text(label, x, y)
    bx, bw = x + 60, w - 60
    pygame.draw.rect(screen, (13, 17, 25), (bx, y + 4, bw, 12))
    mid = bx + int(bw * (0 - vmin) / (vmax - vmin))
    pygame.draw.line(screen, DIM, (mid, y + 3), (mid, y + 17))
    pos = bx + int(bw * (value - vmin) / (vmax - vmin))
    pos = max(bx, min(bx + bw, pos))
    pygame.draw.rect(screen, ACC, (pos - 2, y + 3, 4, 14))
    text("%+.2f" % value, bx + bw + 6, y, DIM)


def draw_hat(cx, cy, hat):
    # hat is an (x, y) tuple from pygame: -1/0/1 per axis, (0,0) = neutral.
    # NOTE: in the tuple y=+1 means UP (verified against the ESP), so the
    # grid below is laid out with +y at the top.
    cells = {(0, 1): "UP", (1, 0): "RIGHT", (0, -1): "DOWN", (-1, 0): "LEFT",
             (1, 1): "UR", (-1, 1): "UL", (1, -1): "DR", (-1, -1): "DL"}
    on = set()
    if hat and (hat[0] or hat[1]):
        on.add((hat[0], hat[1]))
    neutral = not (hat and (hat[0] or hat[1]))
    for (dx, dy), name in cells.items():
        x = cx + dx * 46
        y = cy - dy * 30  # screen y grows downward; hat +y is up
        active = (dx, dy) in on
        col = PRESS if active else (13, 17, 25)
        pygame.draw.rect(screen, col, (x - 20, y - 12, 40, 24), border_radius=5)
        pygame.draw.rect(screen, ACC if active else (42, 52, 70),
                         (x - 20, y - 12, 40, 24), 1, border_radius=5)
        text(name, x - 12, y - 7, ACC if active else DIM)
    # center cell: lights up in the middle (neutral) position
    pygame.draw.rect(screen, PRESS if neutral else (13, 17, 25),
                     (cx - 20, cy - 12, 40, 24), border_radius=5)
    pygame.draw.rect(screen, ACC if neutral else (42, 52, 70),
                     (cx - 20, cy - 12, 40, 24), 1, border_radius=5)
    text("MID", cx - 12, cy - 7, ACC if neutral else DIM)


def handle_event(ev):
    global selected, last_event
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
        # click a device row in the list (rows start at y=70, 22px each)
        idx = (ev.pos[1] - 70) // 22
        if idx in joysticks:
            selected = idx
    return True


def main():
    global selected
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
        text("JoystickMonitor", 16, 12, ACC, big)
        text("LEFT/RIGHT or click: select   R: rescan   ESC: quit", 16, 40, DIM)

        if not joysticks:
            text("no joystick found - plug one in (ESP32 on USB)", 16, 100, DIM)
        else:
            y = 70
            for i in sorted(joysticks):
                j = joysticks[i]
                mark = ">>" if i == selected else "  "
                col = ACC if i == selected else FG
                text("%s [%d] %s" % (mark, i, j.get_name()[:52]), 16, y, col)
                y += 22

        j = joysticks.get(selected)
        if j:
            text("selected: %s" % j.get_name(), 16, 160, ACC)
            text("axes: %d   buttons: %d   hats: %d"
                 % (j.get_numaxes(), j.get_numbuttons(), j.get_numhats()), 16, 184, DIM)
            ay = 214
            for a in range(j.get_numaxes()):
                draw_bar(16, ay, 300, "axis%d" % a, j.get_axis(a))
                ay += 26
            by = 214
            for b in range(j.get_numbuttons()):
                pressed = j.get_button(b)
                pygame.draw.rect(screen, PRESS if pressed else (13, 17, 25),
                                 (340, by, 120, 22), border_radius=5)
                pygame.draw.rect(screen, ACC if pressed else (42, 52, 70),
                                 (340, by, 120, 22), 1, border_radius=5)
                text("btn%d %s" % (b, "PRESSED" if pressed else ""), 348, by + 3,
                     ACC if pressed else DIM)
                by += 28
            for h in range(j.get_numhats()):
                text("hat%d" % h, 500, 214, DIM)
                draw_hat(536, 280, j.get_hat(h))
        text("last event: " + last_event, 16, HEIGHT - 24, DIM)
        pygame.display.flip()
        clock.tick(FPS)
    pygame.quit()


if __name__ == "__main__":
    main()
