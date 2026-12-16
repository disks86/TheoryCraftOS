#!/usr/bin/env python3
"""Writes tests/data/pdf/references.txt, which tests/PdfReaderTest.cpp compares its pictures with: how poppler (pdftoppm) draws the first page of every
sample in tests/data/pdf. A line for each: the file's name, the scale it was drawn at, the size, and the mean colour of 12 by 12 cells as hexadecimal numbers.

    scripts/make_pdf_references.py [originals]          needs pdftoppm and Pillow

`originals` is a folder of the pictures that the jb2_* and jp2_* samples were encoded from (<sample>.png). Where there is one it is the reference, because poppler
misreads some of those files (halftones and refinements with the typical-prediction flag, opacity inside JPEG 2000, one-bit and subsampled channels).
"""
import os
import subprocess
import sys
import tempfile

from PIL import Image

CELLS = 12
here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "data", "pdf")


def password(name):
    return "user" if name.endswith("_pw.pdf") else ""


with open(os.path.join(here, "references.txt"), "w") as out, tempfile.TemporaryDirectory() as folder:
    for name in sorted(os.listdir(here)):
        if not name.endswith(".pdf"):
            continue
        made = os.path.join(folder, "page")
        options = ["-upw", password(name)] if password(name) else []
        subprocess.run(["pdftoppm", "-r", "144", "-f", "1", "-l", "1", "-cropbox", "-singlefile", *options, os.path.join(here, name), made], check=True, stderr=subprocess.DEVNULL)
        picture = Image.open(made + ".ppm").convert("RGB")
        original = os.path.join(sys.argv[1], name[:-4] + ".png") if len(sys.argv) > 1 else ""
        if original and os.path.exists(original):
            picture = Image.open(original).convert("RGB").resize(picture.size, Image.NEAREST)
        cells = picture.resize((CELLS, CELLS), Image.BOX)
        out.write(f"{name} 2 {picture.width} {picture.height} {cells.tobytes().hex()}\n")
