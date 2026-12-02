"""Every colour that draws comes from the theme's tokens (docs/solidcraft/theme.md 4: "nothing hard-coded").

A source file under ui/ or render/ may not spell a colour: no QColor(<digits>) or QColor{<digits>}, no Qt::red / Qt::white / ...
(Qt::transparent is fine), no "#rrggbb" in a string. Allowed: the palette itself (ui/src/Theme.cpp, ui/include/cc/ui/Theme.h),
a line marked `colour-ok: <why>` (the renderer's own defaults until the theme sets them, a mask's white coverage) and a block
between `colour-data begin` and `colour-data end` (data that is colours: a library of materials).

Not yet held to it: ui/src/Icons.cpp, which another pass is redrawing (its colours move to the palette's icon tokens then).
"""

import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[2]
ALLOWED_FILES = {"ui/src/Theme.cpp", "ui/include/cc/ui/Theme.h", "ui/src/Icons.cpp"}
PATTERNS = [
    re.compile(r"QColor\s*[({]\s*(0x[0-9a-fA-F]+|\d)"),
    re.compile(r"Qt::(white|black|red|green|blue|cyan|magenta|yellow|gray|darkGray|lightGray|darkRed|darkGreen|darkBlue|"
               r"darkCyan|darkMagenta|darkYellow|color0|color1)\b"),
    re.compile(r"\"[^\"]*#[0-9a-fA-F]{6}\b[^\"]*\""),
    re.compile(r"'#[0-9a-fA-F]{3,6}'|color\s*:\s*#[0-9a-fA-F]{3,6}"),
]


def offending_lines():
    found = []
    for folder in ("ui", "render"):
        for path in sorted((ROOT / folder).rglob("*")):
            if path.suffix not in (".cpp", ".h"):
                continue
            rel = path.relative_to(ROOT).as_posix()
            if rel in ALLOWED_FILES:
                continue
            in_data = False
            for n, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                if "colour-data begin" in line:
                    in_data = True
                if "colour-data end" in line:
                    in_data = False
                    continue
                if in_data or "colour-ok" in line:
                    continue
                code = line.split("//")[0] if not line.lstrip().startswith("\"") else line
                if any(p.search(code) for p in PATTERNS):
                    found.append(f"{rel}:{n}: {line.strip()}")
    return found


def test_no_hard_coded_colours():
    found = offending_lines()
    assert not found, "colours spelt outside the theme's palette:\n" + "\n".join(found)


def test_the_scan_sees_one():
    # (The patterns themselves: what they must catch, and what they must let by.)
    assert PATTERNS[0].search("QColor(232, 72, 72)") and PATTERNS[0].search("QColor{0, 0, 0}")
    assert PATTERNS[0].search("QColor(0xe0, 0x48, 0x3e)")
    assert not PATTERNS[0].search("QColor(QString::fromStdString(x))") and not PATTERNS[0].search("QColor c = theme::pal().text")
    assert PATTERNS[1].search("p.setPen(Qt::white)") and not PATTERNS[1].search("img.fill(Qt::transparent)")
    assert PATTERNS[2].search('QStringLiteral("color: #e0483e;")')


if __name__ == "__main__":
    print("\n".join(offending_lines()) or "clean")
