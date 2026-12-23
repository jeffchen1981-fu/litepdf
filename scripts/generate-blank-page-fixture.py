#!/usr/bin/env python3
"""
Generate tests/fixtures/blank-1page.pdf, the one-page text-less document of
#258 PR 2 (plan ruling 6) for tests/unit/test_canvas_whole_select_all.cpp.

  Page 1  US Letter, /MediaBox [0 0 612 792], an empty content stream. The only
          one-page document with no text among the fixtures: Select All in the
          strip builds the page synchronously and has no page left to extract,
          so only select_all()'s own drain (spec D6) can clear the selection.

Also writes a scratch zero-page PDF (/Pages with /Kids [] /Count 0) to the
system temp directory, never to tests/fixtures: the probe for the strip's
page_count() > 0 guard (spec 5.2). Its path is printed.

Written as literal uncompressed PDF objects with standard library only, so the
bytes are identical across runs: no timestamps, no /ID, xref offsets computed
from the bytes actually written.

Usage:
  python -I scripts/generate-blank-page-fixture.py
"""

import os
import tempfile

FIXTURE_DIR = os.path.normpath(os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures"))

ZERO_PAGE_NAME = "litepdf-zero-page.pdf"


def stream_obj(dict_body, data):
    """An object body for a stream with `dict_body` entries and raw `data`."""
    return (b"<< " + dict_body + b" /Length " + str(len(data)).encode("ascii")
            + b" >>\nstream\n" + data + b"\nendstream")


def build_pdf(objects):
    """Serialise `objects` (object bodies, numbered 1..n; object 1 is the
    catalog) with a classic xref table whose offsets match the bytes written."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = []
    for number, body in enumerate(objects, start=1):
        offsets.append(len(out))
        out += str(number).encode("ascii") + b" 0 obj\n" + body + b"\nendobj\n"
    xref_pos = len(out)
    out += b"xref\n0 " + str(len(objects) + 1).encode("ascii") + b"\n"
    out += b"0000000000 65535 f \n"           # every entry is exactly 20 bytes
    for off in offsets:
        out += b"%010d 00000 n \n" % off
    out += (b"trailer\n<< /Size " + str(len(objects) + 1).encode("ascii")
            + b" /Root 1 0 R >>\nstartxref\n" + str(xref_pos).encode("ascii")
            + b"\n%%EOF\n")
    return bytes(out)


def blank_page_pdf():
    return build_pdf([
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792]"
        b" /Contents 4 0 R /Resources << >> >>",
        stream_obj(b"", b""),
    ])


def zero_page_pdf():
    return build_pdf([
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [] /Count 0 >>",
    ])


def main():
    # Binary mode: Windows must not translate the \n line ends.
    with open(os.path.join(FIXTURE_DIR, "blank-1page.pdf"), "wb") as f:
        f.write(blank_page_pdf())
    scratch = os.path.join(tempfile.gettempdir(), ZERO_PAGE_NAME)
    with open(scratch, "wb") as f:
        f.write(zero_page_pdf())
    print(scratch)


if __name__ == "__main__":
    main()
