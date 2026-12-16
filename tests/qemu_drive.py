# drives a qemu started with -qmp tcp:127.0.0.1:4444,server,nowait (see tests/README.md):
#   python tests/qemu_drive.py sleep=14 type=root key=tab type=root key=ret move=34,37 click click shot=out.png
# ops: type=<text> key=<qcode[+qcode]> move=x,y (absolute, in mouse steps: half the screen pixels) click wheel=n sleep=s shot=<png>
#      by=x,y (from here) down=left up=left hold=ctrl release=ctrl
import socket, json, sys, time
s = socket.create_connection(("127.0.0.1", 4444)); f = s.makefile("rw")
def rd():
    while True:
        m = json.loads(f.readline())
        if "event" not in m: return m
def cmd(c, **a):
    f.write(json.dumps({"execute": c, "arguments": a} if a else {"execute": c}) + "\n"); f.flush(); return rd()
rd(); cmd("qmp_capabilities")
for op in sys.argv[1:]:
    k, _, v = op.partition("=")
    if k == "shot": print(cmd("screendump", filename=v, format="png"))
    elif k == "sleep": time.sleep(float(v))
    elif k == "type":
        for ch in v:
            m = {" ": "spc", "[": "bracket_left", "]": "bracket_right", "'": "apostrophe", ".": "dot", "/": "slash", ":": "shift-semicolon", "_": "shift-minus", "-": "minus", ">": "shift-dot", "=": "equal", "*": "shift-8", "|": "shift-backslash", "~": "shift-grave_accent", "#": "shift-3", "\"": "shift-apostrophe", "(": "shift-9", ")": "shift-0", "{": "shift-bracket_left", "}": "shift-bracket_right", ";": "semicolon", "\\": "backslash", "<": "shift-comma", ",": "comma", "!": "shift-1", "+": "shift-equal", "&": "shift-7", "?": "shift-slash"}
            key = m.get(ch, ch)
            keys = key.split("-") if key.startswith("shift-") else [key]
            if ch.isupper(): keys = ["shift", ch.lower()]
            cmd("send-key", keys=[{"type": "qcode", "data": x} for x in keys]); time.sleep(0.05)
    elif k == "key": cmd("send-key", keys=[{"type": "qcode", "data": x} for x in v.split("+")])
    elif k == "move":   # absolute: slam to top-left then move
        x, y = map(int, v.split(","))
        for _ in range(150): cmd("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": -10}}, {"type": "rel", "data": {"axis": "y", "value": -10}}]); time.sleep(0.01)
        while x or y:
            dx, dy = max(-10, min(10, x)), max(-10, min(10, y)); x -= dx; y -= dy
            cmd("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": dx}}, {"type": "rel", "data": {"axis": "y", "value": dy}}]); time.sleep(0.03)
    elif k == "by":     # x,y from where the pointer is
        x, y = map(int, v.split(","))
        while x or y:
            dx, dy = max(-10, min(10, x)), max(-10, min(10, y)); x -= dx; y -= dy
            cmd("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": dx}}, {"type": "rel", "data": {"axis": "y", "value": dy}}]); time.sleep(0.03)
    elif k in ("down", "up"):      # a mouse button: down=left ... up=left
        cmd("input-send-event", events=[{"type": "btn", "data": {"down": k == "down", "button": v}}]); time.sleep(0.08)
    elif k in ("hold", "release"): # a key
        cmd("input-send-event", events=[{"type": "key", "data": {"down": k == "hold", "key": {"type": "qcode", "data": v}}}]); time.sleep(0.05)
    elif k == "click":
        cmd("input-send-event", events=[{"type": "btn", "data": {"down": True, "button": "left"}}]); time.sleep(0.08)
        cmd("input-send-event", events=[{"type": "btn", "data": {"down": False, "button": "left"}}])
    elif k == "wheel":
        b = "wheel-down" if int(v) > 0 else "wheel-up"
        for _ in range(abs(int(v))):
            cmd("input-send-event", events=[{"type": "btn", "data": {"down": True, "button": b}}]); cmd("input-send-event", events=[{"type": "btn", "data": {"down": False, "button": b}}]); time.sleep(0.05)
