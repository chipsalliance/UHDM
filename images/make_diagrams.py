#!/usr/bin/env python3
"""Draws images/UHDM.png and images/UHDM_future.png (960x540).

    pip install pillow && python3 images/make_diagrams.py

Rendered at 2x and downsampled, with the DejaVu Sans fonts.
"""

import os
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
W, H, S = 960, 540, 2          # S: supersampling
FONTS = "/usr/share/fonts/truetype/dejavu/"
GREEN, RED, ORANGE = "#b6d7a8", "#ff0000", "#ff9900"
PAPER, EDGE, DARK = "#eeeeee", "#666666", "#595959"
BLUE, PURPLE, AMBER = "#0000ff", "#9900ff", "#f1a22e"


def font(size, bold=True):
    return ImageFont.truetype(
        FONTS + ("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf"), size * S)


class Canvas:
    def __init__(self):
        self.im = Image.new("RGB", (W * S, H * S), "white")
        self.d = ImageDraw.Draw(self.im)

    def box(self, x, y, w, h, fill, outline=None, width=1):
        self.d.rectangle([x * S, y * S, (x + w) * S, (y + h) * S], fill=fill,
                         outline=outline, width=width * S)

    def text(self, x, y, lines, size=13, bold=True, fill="black", anchor="mm",
             gap=1.25):
        """`lines`: strings, or (string, colour) pairs; centred on (x, y)."""
        f = font(size, bold)
        step = size * gap
        y0 = y - step * (len(lines) - 1) / 2
        for i, ln in enumerate(lines):
            s, c = ln if isinstance(ln, tuple) else (ln, fill)
            self.d.text((x * S, (y0 + i * step) * S), s, font=f, fill=c,
                        anchor=anchor)

    def block(self, x, y, w, h, label, outline=RED, size=13):
        self.box(x, y, w, h, GREEN, outline, 3)
        self.text(x + w / 2, y + h / 2, label.split("\n"), size)

    def doc(self, x, y, w, h, fill=PAPER):
        """A sheet with a wavy bottom edge."""
        pts = [(x, y), (x + w, y), (x + w, y + h - 6)]
        for i in range(21):                      # the wave, right to left
            t = i / 20
            wave = 6 * (1 if t < 0.5 else -1) * (1 - abs(4 * (t % 0.5) - 1) ** 2)
            pts.append((x + w * (1 - t), y + h - 6 + wave))
        self.d.polygon([(px * S, py * S) for px, py in pts], fill=fill,
                       outline=EDGE)

    def docs(self, x, y, w, h, lines, size=13):
        for k in (2, 1, 0):                      # a stack of three sheets
            self.doc(x + 12 * k, y - 9 * k, w, h)
        self.text(x + 10, y + h / 2 - 4, lines, size, anchor="lm")

    def line(self, pts, width=4, fill=DARK):
        self.d.line([(px * S, py * S) for px, py in pts], fill=fill,
                    width=width * S, joint="curve")

    def arrow(self, pts, width=4, fill=DARK, head=14):
        (x0, y0), (x1, y1) = pts[-2], pts[-1]
        n = max(abs(x1 - x0) + abs(y1 - y0), 1)
        ux, uy = (x1 - x0) / n, (y1 - y0) / n
        bx, by = x1 - ux * head, y1 - uy * head
        self.line(pts[:-1] + [(bx, by)], width, fill)
        self.d.polygon([(x1 * S, y1 * S),
                        ((bx - uy * head * .55) * S, (by + ux * head * .55) * S),
                        ((bx + uy * head * .55) * S, (by - ux * head * .55) * S)],
                       fill=fill)

    def dashed(self, x, y, w, h, width=2, dash=9, gap=6, fill=DARK):
        def seg(xa, ya, xb, yb):
            n = max(abs(xb - xa), abs(yb - ya))
            ux, uy = (xb - xa) / n, (yb - ya) / n
            t = 0
            while t < n:
                e = min(t + dash, n)
                self.line([(xa + ux * t, ya + uy * t), (xa + ux * e, ya + uy * e)],
                          width, fill)
                t += dash + gap
        seg(x, y, x + w, y); seg(x + w, y, x + w, y + h)
        seg(x + w, y + h, x, y + h); seg(x, y + h, x, y)

    def save(self, name):
        self.im.resize((W, H), Image.LANCZOS).save(os.path.join(HERE, name),
                                                   optimize=True)


def overview():
    c = Canvas()
    c.text(480, 44, ["UHDM"], 54)

    # Sources: SystemVerilog and VHDL.
    c.docs(22, 126, 134, 58, ["SystemVerilog", "Design"])
    c.docs(22, 232, 134, 58, ["VHDL Design", "(VHDL-2019,", "Alpha)"], 12)
    c.arrow([(184, 153), (243, 153)])
    c.arrow([(184, 256), (293, 256)])

    # Parsers.
    c.dashed(216, 105, 236, 200)
    c.block(246, 130, 146, 46, "Verible")
    c.block(272, 176, 146, 46, "slang-uhdm")
    c.block(296, 222, 146, 54, "Surelog\nSV + VHDL")
    c.text(226, 287, ["Parsers"], 15, anchor="lm")
    c.doc(292, 318, 154, 38, ORANGE)
    c.text(304, 334, ["libuhdm.a"], 13, anchor="lm")
    c.arrow([(369, 318), (369, 279)])

    # The serialized design.
    c.arrow([(420, 199), (490, 199)])
    c.doc(492, 122, 154, 168)
    c.text(569, 199, [("On disk-", BLUE), ("Serialized Design", BLUE),
                      "expressed with", "one Object Model",
                      ("SystemVerilog", PURPLE), ("+ VHDL (Alpha)", PURPLE)], 13)
    c.arrow([(646, 199), (716, 199)])

    # Tools.
    c.dashed(668, 105, 238, 200)
    c.block(684, 130, 146, 46, "uhdm2rtlil\n+ Yosys", size=12)
    c.block(722, 176, 146, 46, "...", outline=EDGE)
    c.block(750, 222, 146, 54, "Verilator")
    c.text(678, 287, ["Tools"], 15, anchor="lm")
    c.doc(748, 318, 154, 38, ORANGE)
    c.text(760, 334, ["libuhdm.a"], 13, anchor="lm")
    c.arrow([(823, 318), (823, 279)])

    # Results.
    c.docs(612, 396, 190, 72, ["- Simulation results", "- Gate level netlist",
                               "..."])
    c.arrow([(898, 249), (922, 249), (922, 430), (838, 430)])
    c.save("UHDM.png")


def roadmap():
    c = Canvas()
    c.text(22, 44, ["Roadmap"], 46, anchor="lm")

    # The UHDM spine.
    c.box(490, 0, 54, H, "#cfe2f3")
    c.dashed(486, -10, 62, H + 20, width=6, dash=26, gap=16, fill="black")
    c.text(517, 290, ["U", "H", "D", "M"], 40, gap=1.45)

    # Front ends.
    c.text(360, 46, ["Frontend", "“Language Support”"], 15)
    c.dashed(232, 96, 236, 426)
    c.docs(38, 136, 144, 62, ["SystemVerilog", "Design"])
    c.block(300, 106, 150, 38, "Verible")
    c.block(300, 152, 150, 38, "slang-uhdm")
    c.block(300, 198, 150, 38, "Surelog")
    c.arrow([(206, 166), (286, 166)])
    for y in (125, 171, 217):
        c.arrow([(452, y), (486, y)], head=11)

    c.docs(38, 268, 144, 62, ["VHDL Design", "(VHDL-2019)"])
    c.block(300, 268, 150, 62, "Surelog\nVHDL-2019 (Alpha)", size=11)
    c.arrow([(206, 299), (286, 299)])
    c.arrow([(450, 299), (486, 299)])
    c.text(375, 348, ["mixed SV / VHDL designs", "precompiled IEEE library"],
           10, bold=False)

    c.docs(38, 416, 144, 62, ["Chisel"])
    c.box(300, 414, 150, 62, "white", AMBER, 3)
    c.text(375, 445, ["future"], 13, fill=EDGE)
    c.arrow([(206, 447), (286, 447)], fill="#b7b7b7")

    # Back ends.
    c.text(574, 46, ["Backend", "Synthesizable"], 15, anchor="lm")
    c.block(658, 104, 150, 60, "")
    c.text(744, 123, ["Yosys"], 13)
    c.block(658, 232, 150, 58, "")
    c.text(733, 274, ["Verilator"], 13)
    c.block(532, 112, 148, 158, "")
    c.text(600, 191, ["uhdm2rtlil", "Synthesizable", "Bridge"], 13)
    c.d.rounded_rectangle([666 * S, 148 * S, 758 * S, 256 * S], radius=16 * S,
                          fill=PAPER, outline="black", width=3 * S)
    c.text(712, 186, ["Feature", "Extraction", "Common", "Functionality"], 9,
           bold=False)
    c.text(712, 234, ["Counters /", "Muxes / etc"], 9)

    c.dashed(548, 304, 440, 0.01, width=6, dash=26, gap=16, fill="black")
    c.text(574, 340, ["Backend", "Simulatable"], 15, anchor="lm")
    c.block(542, 378, 150, 50, "Icarus")
    c.block(542, 446, 150, 62, "New distributed\nSimulator", outline=AMBER, size=12)
    c.text(846, 430, ["UVM"], 46, bold=False)
    c.save("UHDM_future.png")


if __name__ == "__main__":
    overview()
    roadmap()
