#!/usr/bin/env python3
"""
Generate tests/fixtures/snippet.pdf, the fixture for the search-result snippet
tests in tests/unit/test_hit_snippet.cpp (#272).

Page index -> what it pins:

  0  A match at the very start of the page ("Alpha") and one at the very end
     ("omega").
  1  A phrase that wraps over a line end ("wrapped phrase"): one match, two quads.
  2  A word hyphenated over a line end ("exam-" / "ple").
  3  CJK text with the keyword U+4E2D U+6587 in the middle of a long line.
  4  The word "needle" twice, in different text.
  5  An ellipsis character (U+2026). MuPDF searches it as three dots, so "."
     matches three times on one character.

Byte-reproducible: rl_config.invariant pins the timestamp and document ID, and
pageCompression=0 leaves no zlib stream whose bytes would depend on the
interpreter's zlib build. Generated with reportlab==4.4.10.

Usage:
  python scripts/generate-snippet-fixture.py           # write the fixture
  python scripts/generate-snippet-fixture.py --check   # exit 1 if it would change
"""

import argparse
import io
import os
import sys

from reportlab import rl_config

rl_config.invariant = 1

from reportlab.lib.colors import black, white  # noqa: E402
from reportlab.pdfbase import pdfmetrics  # noqa: E402
from reportlab.pdfbase.cidfonts import UnicodeCIDFont  # noqa: E402
from reportlab.pdfgen import canvas  # noqa: E402

PAGE_W, PAGE_H = 612, 792  # US Letter, points

OUT_PATH = os.path.normpath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    "..", "tests", "fixtures", "snippet.pdf"))

# U+4E00..U+4E13 around the keyword, so each expected character is easy to name.
CJK_LINE = ("".join(chr(0x4E00 + i) for i in range(20))
            + "\u4e2d\u6587"
            + "".join(chr(0x5200 + i) for i in range(20)))

PAGES = [
    ("Helvetica", ["Alpha begins this page of text.",
                   "The very last word is omega"]),
    ("Helvetica", ["The opening text ends with wrapped",
                   "phrase and then goes on for a while."]),
    ("Helvetica", ["This line ends with an exam-",
                   "ple of a broken word."]),
    ("STSong-Light", [CJK_LINE]),
    ("Helvetica", ["You will find a red needle under the bed.",
                   "There is also a blue needle in the box."]),
    ("Helvetica", ["Wait\u2026 done"]),
]


def build():
    pdfmetrics.registerFont(UnicodeCIDFont("STSong-Light"))
    buf = io.BytesIO()
    c = canvas.Canvas(buf, pagesize=(PAGE_W, PAGE_H), pageCompression=0)
    for font, lines in PAGES:
        # Explicit white page fill; see generate-search-fixture.py for why.
        c.setFillColor(white)
        c.rect(0, 0, PAGE_W, PAGE_H, fill=1, stroke=0)
        c.setFillColor(black)
        c.setFont(font, 12)
        for i, line in enumerate(lines):
            c.drawString(36, 720 - 14 * i, line)
        c.showPage()
    c.save()
    return buf.getvalue()


def main():
    parser = argparse.ArgumentParser(
        description="Generate tests/fixtures/snippet.pdf")
    parser.add_argument("--check", action="store_true",
                        help="exit 1 if the committed fixture would change")
    args = parser.parse_args()

    data = build()
    if b"/FlateDecode" in data:
        print("snippet.pdf unexpectedly contains a compressed stream",
              file=sys.stderr)
        return 1

    if args.check:
        with open(OUT_PATH, "rb") as f:
            if f.read() != data:
                print("tests/fixtures/snippet.pdf is stale; rerun without --check",
                      file=sys.stderr)
                return 1
        return 0

    with open(OUT_PATH, "wb") as f:
        f.write(data)
    print("wrote %s (%d bytes)" % (OUT_PATH, len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
