#!/usr/bin/env python3
"""Dev-only preview fixtures generator (never packaged).

Writes neutral PNG/JPG/GIF/BMP/WEBP/TIFF/TGA art, text samples, vector PDF and AI-as-PDF,
hand-built PSD/PSB containers (high-res merged composite + embedded 160 px thumbnail 1036/1033),
DOS EPS TIFF preview / EPSI hex bitmap, INDD/AI XMP thumbnail fixtures, audio samples, corrupt
and unsupported cases, reference PNGs and manifest.tsv under build/qa/preview-fixtures.

Usage: python scripts/make-preview-fixtures.py [--out <dir>]
"""
import argparse
import base64
import io
import math
import struct
import wave
import zipfile
from pathlib import Path

from PIL import Image, ImageDraw

try:
    import docx
    from docx.shared import Pt, RGBColor, Inches
    import openpyxl
    from pptx import Presentation
    from pptx.util import Inches as PptInches, Pt as PptPt
    from pptx.dml.color import RGBColor as PptRGB
    from pptx.enum.shapes import MSO_SHAPE
except Exception as exc:  # pragma: no cover - dev fixture generator dependency check
    docx = openpyxl = Presentation = None
    print(f"WARN office fixture libs missing: {exc}")

BG = (242, 244, 247)
PALETTES = {
    "std": {"bar": (42, 104, 214), "left": (219, 48, 42), "right": (44, 168, 88), "circle": (246, 190, 24)},
    "psb": {"bar": (122, 64, 200), "left": (30, 168, 200), "right": (240, 124, 36), "circle": (218, 62, 148)},
    "eps": {"bar": (20, 90, 88), "left": (196, 80, 24), "right": (70, 140, 40), "circle": (240, 200, 40)},
    "indd": {"bar": (70, 50, 160), "left": (200, 60, 80), "right": (30, 150, 140), "circle": (245, 180, 30)},
    "bw": {"bar": (0, 0, 0), "left": (0, 0, 0), "right": (0, 0, 0), "circle": (0, 0, 0), "bg": (255, 255, 255)},
}
SAMPLES = [
    ("bar", 0.50, 0.10),
    ("left", 0.25, 0.50),
    ("right", 0.73, 0.50),
    ("circle", 0.50, 0.82),
    ("bg", 0.50, 0.23),
]


def art_image(w, h, palette):
    pal = PALETTES[palette]
    img = Image.new("RGB", (w, h), pal.get("bg", BG))
    d = ImageDraw.Draw(img)
    d.rectangle([int(0.05 * w), int(0.04 * h), int(0.95 * w), int(0.16 * h)], fill=pal["bar"])
    d.rectangle([int(0.10 * w), int(0.30 * h), int(0.40 * w), int(0.70 * h)], fill=pal["left"])
    d.rectangle([int(0.58 * w), int(0.30 * h), int(0.88 * w), int(0.70 * h)], fill=pal["right"])
    cx, cy = int(0.50 * w), int(0.82 * h)
    rx, ry = int(0.12 * w), int(0.14 * h)
    d.ellipse([cx - rx, cy - ry, cx + rx, cy + ry], fill=pal["circle"])
    return img


def sample_color(palette, key):
    pal = PALETTES[palette]
    return pal[key] if key in pal else pal.get(key, BG)


def sample_spec(palette):
    # Normalized x,y,expected R,G,B separated by ';'
    parts = []
    for key, x, y in SAMPLES:
        r, g, b = sample_color(palette, key)
        parts.append(f"{x:.3f},{y:.3f},{r},{g},{b}")
    return ";".join(parts)


def pdf_bytes(w=720, h=480, palette="std"):
    pal = PALETTES[palette]
    def col(c):
        return f"{c[0]/255:.4f} {c[1]/255:.4f} {c[2]/255:.4f}"
    ops = []
    ops.append(f"{col(pal.get('bg', BG))} rg 0 0 {w} {h} re f")
    # Top bar (top-normal y 0.04..0.16 -> PDF y 0.84..0.96)
    ops.append(f"{col(pal['bar'])} rg {0.05*w:.2f} {0.84*h:.2f} {0.90*w:.2f} {0.12*h:.2f} re f")
    # Left rect (top-normal y 0.30..0.70, symmetric)
    ops.append(f"{col(pal['left'])} rg {0.10*w:.2f} {0.30*h:.2f} {0.30*w:.2f} {0.40*h:.2f} re f")
    # Right rect
    ops.append(f"{col(pal['right'])} rg {0.58*w:.2f} {0.30*h:.2f} {0.30*w:.2f} {0.40*h:.2f} re f")
    # Circle/ellipse centered top-normal (0.50, 0.82) -> PDF y 0.18h, rx 0.12w, ry 0.14h
    cx, cy = 0.50 * w, (1.0 - 0.82) * h
    rx, ry = 0.12 * w, 0.14 * h
    k = 0.5522847498
    ops.append(f"{col(pal['circle'])} rg")
    ops.append(f"{cx + rx:.2f} {cy:.2f} m")
    ops.append(f"{cx + rx:.2f} {cy + k * ry:.2f} {cx + k * rx:.2f} {cy + ry:.2f} {cx:.2f} {cy + ry:.2f} c")
    ops.append(f"{cx - k * rx:.2f} {cy + ry:.2f} {cx - rx:.2f} {cy + k * ry:.2f} {cx - rx:.2f} {cy:.2f} c")
    ops.append(f"{cx - rx:.2f} {cy - k * ry:.2f} {cx - k * rx:.2f} {cy - ry:.2f} {cx:.2f} {cy - ry:.2f} c")
    ops.append(f"{cx + k * rx:.2f} {cy - ry:.2f} {cx + rx:.2f} {cy - k * ry:.2f} {cx + rx:.2f} {cy:.2f} c f")
    content = ("\n".join(ops) + "\n").encode("ascii")
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] /Contents 4 0 R >>".encode("ascii"),
        b"<< /Length " + str(len(content)).encode("ascii") + b" >>\nstream\n" + content + b"endstream",
    ]
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offs = []
    for i, obj in enumerate(objs):
        offs.append(len(out))
        out.extend(f"{i+1} 0 obj\n".encode("ascii") + obj + b"\nendobj\n")
    xref = len(out)
    out.extend(f"xref\n0 {len(objs)+1}\n".encode("ascii"))
    out.extend(b"0000000000 65535 f \n")
    for off in offs:
        out.extend(f"{off:010d} 00000 n \n".encode("ascii"))
    out.extend(
        f"trailer\n<< /Size {len(objs)+1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n".encode("ascii")
    )
    return bytes(out)


def thumbnail_resource(jpeg, w, h, res_id=1036):
    widthbytes = ((w * 24 + 31) // 32) * 4
    total = widthbytes * h
    data = struct.pack(">IIIIIIHH", 1, w, h, widthbytes, total, len(jpeg), 24, 1) + jpeg
    name = b"\x00\x00"  # empty Pascal string padded even
    block = b"8BIM" + struct.pack(">H", res_id) + name + struct.pack(">I", len(data)) + data
    if len(data) & 1:
        block += b"\x00"
    return block


def packbits_row(row):
    out = bytearray()
    i = 0
    n = len(row)
    while i < n:
        run = 1
        while i + run < n and run < 128 and row[i + run] == row[i]:
            run += 1
        if run >= 3:
            out.append((257 - run) & 0xFF)
            out.append(row[i])
            i += run
        else:
            start = i
            lit = 0
            while i < n and lit < 128:
                # stop before a run of >=3
                if i + 2 < n and row[i] == row[i + 1] == row[i + 2]:
                    break
                i += 1
                lit += 1
            out.append(lit - 1)
            out.extend(row[start:start + lit])
    return bytes(out)


def psd_bytes(img, version=1, compression="raw", thumb_id=1036, thumb_img=None,
              include_resource=True, include_image=True, include_thumb=True, palette="std"):
    w, h = img.size
    channels = 3
    thumb = thumb_img if thumb_img is not None else art_image(160, max(1, int(160 * h / w)), palette)
    tj = io.BytesIO()
    thumb.save(tj, "JPEG", quality=88)
    jpeg = tj.getvalue()
    header = b"8BPS" + struct.pack(">H", version) + b"\x00" * 6 + struct.pack(">HIIHH", channels, h, w, 8, 3)
    color = struct.pack(">I", 0)
    resources = b""
    if include_resource:
        resources = thumbnail_resource(jpeg, thumb.size[0], thumb.size[1], thumb_id)
    res_blk = struct.pack(">I", len(resources)) + resources
    if version == 2:
        layer_blk = struct.pack(">Q", 0)
    else:
        layer_blk = struct.pack(">I", 0)
    body = bytearray(header + color + res_blk + layer_blk)
    if include_image:
        px = img.convert("RGB").load()
        r_plane = bytes(px[x, y][0] for y in range(h) for x in range(w))
        g_plane = bytes(px[x, y][1] for y in range(h) for x in range(w))
        b_plane = bytes(px[x, y][2] for y in range(h) for x in range(w))
        planes = (r_plane, g_plane, b_plane)
        if compression == "rle":
            body.extend(struct.pack(">H", 1))
            rows = []
            encoded = []
            for plane in planes:
                for y in range(h):
                    row = packbits_row(plane[y * w:(y + 1) * w])
                    rows.append(len(row))
                    encoded.append(row)
            if version == 2:
                body.extend(struct.pack(f">{len(rows)}I", *rows))
            else:
                body.extend(struct.pack(f">{len(rows)}H", *rows))
            for row in encoded:
                body.extend(row)
        else:
            body.extend(struct.pack(">H", 0))
            for plane in planes:
                body.extend(plane)
    return bytes(body)


def dos_eps_bytes(tiff_bytes, ps_stub):
    magic = b"\xc5\xd0\xd3\xc6"
    ps_start = 30
    ps_len = len(ps_stub)
    wmf_start = 0
    wmf_len = 0
    tiff_start = 30 + ps_len
    tiff_len = len(tiff_bytes)
    header = magic + struct.pack("<IIIIIIH", ps_start, ps_len, wmf_start, wmf_len, tiff_start, tiff_len, 0xFFFF)
    return header + ps_stub + tiff_bytes


def epsi_bytes(w=200, h=120, palette="bw"):
    pal = PALETTES[palette]
    img = Image.new("1", (w, h), 1)  # white background
    d = ImageDraw.Draw(img)
    d.rectangle([int(0.05 * w), int(0.04 * h), int(0.95 * w), int(0.16 * h)], fill=0)
    d.rectangle([int(0.10 * w), int(0.30 * h), int(0.40 * w), int(0.70 * h)], fill=0)
    d.rectangle([int(0.58 * w), int(0.30 * h), int(0.88 * w), int(0.70 * h)], fill=0)
    cx, cy = int(0.50 * w), int(0.82 * h)
    rx, ry = int(0.12 * w), int(0.14 * h)
    d.ellipse([cx - rx, cy - ry, cx + rx, cy + ry], fill=0)
    row_bytes = (w + 7) // 8
    pix = img.load()
    lines = [
        "%!PS-Adobe-3.0 EPSF-3.0",
        f"%%BoundingBox: 0 0 {w} {h}",
        f"%%BeginPreview: {w} {h} 1 {h}",
    ]
    for y in range(h):
        row = bytearray(row_bytes)
        for x in range(w):
            if (pix[x, y] != 0):
                row[x // 8] |= 0x80 >> (x % 8)
        lines.append(row.hex())
    lines.append("%%EndPreview")
    lines.append("showpage")
    lines.append("%%EOF")
    return ("\n".join(lines) + "\n").encode("ascii")


def xmp_bytes(jpeg, title="Preview QA"):
    b64 = base64.b64encode(jpeg).decode("ascii")
    xml = (
        '<?xpacket begin="\ufeff" id="W5M0MpCehiHzreSzNTczkc9d"?>\n'
        '<x:xmpmeta xmlns:x="adobe:ns:meta/">\n'
        '<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">\n'
        f'<rdf:Description xmlns:xmp="http://ns.adobe.com/xap/1.0/" xmlns:xapGImg="http://ns.adobe.com/xap/1.0/g/img/" xmp:CreatorTool="{title}">\n'
        '<xmp:Thumbnails><rdf:Alt><rdf:li rdf:parseType="Resource">\n'
        f'<xapGImg:image>{b64}</xapGImg:image>\n'
        '<xapGImg:width>480</xapGImg:width><xapGImg:height>320</xapGImg:height>\n'
        '</rdf:li></rdf:Alt></xmp:Thumbnails>\n'
        '</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end="w"?>\n'
    )
    return b"\x00\x01\x02INDD-BINARY-HEADER\x00" + xml.encode("utf-8") + b"\x00\xff\xfe" * 16


def make_wav(path):
    rate = 22050
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        frames = bytearray()
        for i in range(rate // 2):
            v = int(8000 * math.sin(2 * math.pi * 440 * i / rate))
            frames += struct.pack("<h", v)
        w.writeframes(bytes(frames))


def make_mp3_with_art(path, jpeg):
    # Minimal ID3v2.3 (TIT2 + APIC) followed by valid silent MPEG1 Layer3 frames.
    def frame(fid, payload):
        return fid + struct.pack(">I", len(payload)) + b"\x00\x00" + payload
    tit2 = frame(b"TIT2", b"\x00Preview QA Tone")
    apic = frame(b"APIC", b"\x00image/jpeg\x00\x03\x00" + jpeg)
    body = tit2 + apic + b"\x00" * 64
    n = len(body)
    sync = bytes([(n >> 21) & 0x7F, (n >> 14) & 0x7F, (n >> 7) & 0x7F, n & 0x7F])
    header = b"ID3\x03\x00\x00" + sync
    mpeg_frame_len = 417
    mpeg = bytes([0xFF, 0xFB, 0x90, 0x64]) + b"\x00" * (mpeg_frame_len - 4)
    path.write_bytes(header + body + mpeg * 80)


def write_manifest(out_dir, rows):
    lines = ["file\tmode\tkind\tmin_w\tmin_h\tlarge_min_w\tlarge_min_h\taspect\tsamples\tnotes"]
    for r in rows:
        lines.append("\t".join(str(x) for x in r))
    (out_dir / "manifest.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8")


ASPECTS = {
    "sample.png": 1.6, "sample.jpg": 1.6, "sample.gif": 1.6, "sample.bmp": 1.6,
    "sample.webp": 1.6, "sample.tif": 1.6, "sample.tga": 1.6, "sample.ico": 1.0,
    "wide.png": 4.0, "tall.png": 0.25, "tiny.png": 1.0,
    "sample.pdf": 1.5, "sample.ai": 1.5, "ai_xmp.ai": 1.6,
    "psd_highres.psd": 1.5, "psd_rle.psd": 1.6, "psb_highres.psb": 1.6,
    "psd_legacy.psd": 160 / 106, "psd_thumb_only.psd": 160 / 106,
    "eps_tiff.eps": 1.5, "eps_hex.epsi": 200 / 120,
    "sample.indd": 1.5, "template.indt": 1.5,
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="build/qa/preview-fixtures")
    args = ap.parse_args()
    out = Path(args.out)
    ref = out / "reference"
    ref.mkdir(parents=True, exist_ok=True)
    rows = []

    def add(name, mode, kind, min_w, min_h, lmin_w, lmin_h, palette, notes="", samples=None, aspect=None):
        rows.append([name, mode, kind, min_w, min_h, lmin_w, lmin_h,
                     f"{(aspect if aspect is not None else ASPECTS.get(name, 0)):.4f}",
                     samples if samples is not None else sample_spec(palette), notes])

    # ---- Standard images ----
    art = art_image(640, 400, "std")
    art.save(ref / "art_std.png")
    for name, fmt, kwargs in [
        ("sample.png", "PNG", {}),
        ("sample.jpg", "JPEG", {"quality": 95}),
        ("sample.gif", "GIF", {"adaptive": True}),
        ("sample.bmp", "BMP", {}),
        ("sample.webp", "WEBP", {"lossless": True}),
        ("sample.tif", "TIFF", {"compression": "tiff_lzw"}),
        ("sample.tga", "TGA", {}),
        ("sample.ico", "ICO", {"sizes": [(256, 256)]}),
    ]:
        src = art
        if fmt == "ICO":
            src = art.resize((256, 256))
        src.save(out / name, fmt, **kwargs)
        add(name, "required", "Image", 300, 180, 0, 0, "std", f"{fmt} via WIC/shell")
    wide = art_image(1600, 400, "std")
    wide.save(out / "wide.png")
    wide.save(ref / "wide.png")
    add("wide.png", "required", "Image", 400, 100, 0, 0, "std", "letterbox wide 4:1")
    tall = art_image(400, 1600, "std")
    tall.save(out / "tall.png")
    tall.save(ref / "tall.png")
    add("tall.png", "required", "Image", 100, 500, 0, 0, "std", "letterbox tall 1:4")
    tiny = art_image(32, 32, "std")
    tiny.save(out / "tiny.png")
    add("tiny.png", "required", "Image", 32, 32, 0, 0, "std", "tiny source, capped upscale")

    # ---- PDF / AI PDF-compatible / AI XMP ----
    pdf = pdf_bytes(720, 480, "std")
    (out / "sample.pdf").write_bytes(pdf)
    (out / "sample.ai").write_bytes(pdf)
    art.save(ref / "pdf_std.png")
    art.save(ref / "psd_std.png")
    add("sample.pdf", "required", "Pdf", 400, 280, 600, 400, "std", "vector PDF first page render")
    add("sample.ai", "required", "Pdf", 400, 280, 600, 400, "std", "AI PDF-compatible first page render")
    xmp_jpeg = io.BytesIO()
    art.resize((480, 300)).save(xmp_jpeg, "JPEG", quality=90)
    (out / "ai_xmp.ai").write_bytes(xmp_bytes(xmp_jpeg.getvalue(), "AI XMP QA"))
    add("ai_xmp.ai", "required", "Document", 200, 120, 0, 0, "std", "AI non-PDF XMP thumbnail")
    art.save(ref / "ai_xmp.png")

    # ---- PSD / PSB ----
    psd_big = art_image(1200, 800, "std")
    psd_big.save(ref / "psd_highres.png")
    (out / "psd_highres.psd").write_bytes(psd_bytes(psd_big, version=1, compression="raw", thumb_id=1036, palette="std"))
    add("psd_highres.psd", "required", "Document", 300, 180, 900, 600, "std", "PSD raw merged composite 1200x800 + 160 thumb")
    psd_rle = art_image(800, 500, "std")
    (out / "psd_rle.psd").write_bytes(psd_bytes(psd_rle, version=1, compression="rle", thumb_id=1036, palette="std"))
    add("psd_rle.psd", "required", "Document", 300, 180, 500, 300, "std", "PSD PackBits RLE composite")
    psb_big = art_image(1024, 640, "psb")
    psb_big.save(ref / "psb_highres.png")
    (out / "psb_highres.psb").write_bytes(psd_bytes(psb_big, version=2, compression="rle", thumb_id=1036, palette="psb"))
    add("psb_highres.psb", "required", "Document", 300, 180, 700, 400, "psb", "PSB 4-byte RLE rows + composite")
    legacy_psd = psd_bytes(psd_big.resize((160, 107)), version=1, compression="raw", thumb_id=1033,
                           thumb_img=psd_big.resize((160, 107)), include_image=False, palette="std")
    (out / "psd_legacy.psd").write_bytes(legacy_psd)
    add("psd_legacy.psd", "required", "Document", 120, 70, 0, 0, "std", "legacy thumbnail 1033 fallback")
    thumb_only = psd_bytes(psd_big, version=1, compression="raw", thumb_id=1036, palette="std", include_image=False)
    (out / "psd_thumb_only.psd").write_bytes(thumb_only)
    add("psd_thumb_only.psd", "required", "Document", 120, 70, 0, 0, "std", "1036 thumbnail only fallback")

    # ---- EPS / EPSI ----
    eps_art = art_image(600, 400, "eps")
    eps_art.save(ref / "eps_tiff.png")
    tiff_buf = io.BytesIO()
    eps_art.save(tiff_buf, "TIFF", compression="tiff_lzw")
    stub = b"%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: 0 0 600 400\nshowpage\n%%EOF\n"
    (out / "eps_tiff.eps").write_bytes(dos_eps_bytes(tiff_buf.getvalue(), stub))
    add("eps_tiff.eps", "required", "Document", 300, 180, 500, 300, "eps", "DOS EPS binary header TIFF preview 600x400")
    (out / "eps_hex.epsi").write_bytes(epsi_bytes(200, 120, "bw"))
    add("eps_hex.epsi", "required", "Document", 180, 100, 0, 0, "bw", "EPSI hex 1-bit bitmap -> BMP")

    # ---- INDD XMP best effort ----
    indd_art = art_image(480, 320, "indd")
    indd_art.save(ref / "indd_xmp.png")
    ij = io.BytesIO()
    indd_art.save(ij, "JPEG", quality=90)
    (out / "sample.indd").write_bytes(xmp_bytes(ij.getvalue(), "INDD XMP QA"))
    add("sample.indd", "required", "Document", 200, 120, 0, 0, "indd", "INDD XMP thumbnail (proprietary, best effort)")
    (out / "template.indt").write_bytes(xmp_bytes(ij.getvalue(), "INDT XMP QA"))
    add("template.indt", "required", "Document", 200, 120, 0, 0, "indd", "INDT XMP thumbnail")

    # ---- Text ----
    (out / "sample.txt").write_text("LightExplorer preview QA\r\nLine two: 0123456789\r\n", encoding="utf-8")
    add("sample.txt", "required", "Text", 0, 0, 0, 0, "std", "plain text")
    (out / "sample.md").write_text("# Preview QA\n\n- **Bold** item\n- Second item\n", encoding="utf-8")
    add("sample.md", "required", "Text", 0, 0, 0, 0, "std", "Markdown text")
    (out / "sample.csv").write_text("name,value,color\nalpha,10,red\nbeta,20,green\n", encoding="utf-8")
    add("sample.csv", "required", "Text", 0, 0, 0, 0, "std", "CSV text")
    (out / "sample.json").write_text('{"name": "Preview QA", "items": [1, 2, 3]}\n', encoding="utf-8")
    add("sample.json", "required", "Text", 0, 0, 0, 0, "std", "JSON text")
    (out / "sample.xml").write_text('<?xml version="1.0"?><root><item>Preview QA</item></root>\n', encoding="utf-8")
    add("sample.xml", "required", "Text", 0, 0, 0, 0, "std", "XML text")
    (out / "settings.ini").write_text("[preview]\nwidth=320\nmode=qa\n", encoding="utf-8")
    add("settings.ini", "required", "Text", 0, 0, 0, 0, "std", "INI text")
    (out / "sample.log").write_text("2026-01-01 09:00:00 INFO preview log line\n", encoding="utf-8")
    add("sample.log", "required", "Text", 0, 0, 0, 0, "std", "LOG text")

    # ---- Audio ----
    make_wav(out / "sample.wav")
    add("sample.wav", "optional", "Audio", 0, 0, 0, 0, "std", "WAV album art via shell (fallback ok if unavailable)")
    mp3_art = io.BytesIO()
    art.resize((300, 300)).save(mp3_art, "JPEG", quality=90)
    make_mp3_with_art(out / "sample_art.mp3", mp3_art.getvalue())
    add("sample_art.mp3", "optional", "Audio", 200, 200, 0, 0, "std", "MP3 ID3 APIC album art via shell")

    # ---- Corrupt / truncated / unsupported (must fail gracefully, never crash) ----
    bad_psd = psd_bytes(art_image(200, 120, "std"), version=1, compression="raw", palette="std", include_image=False)
    (out / "corrupt_psd.psd").write_bytes(bad_psd[:60])
    add("corrupt_psd.psd", "corrupt", "Document", 0, 0, 0, 0, "std", "truncated PSD")
    (out / "corrupt_pdf.pdf").write_bytes(b"%PDF-1.5\nthis is not a valid pdf\n")
    add("corrupt_pdf.pdf", "corrupt", "Pdf", 0, 0, 0, 0, "std", "malformed PDF")
    (out / "corrupt_eps.eps").write_bytes(b"\xc5\xd0\xd3\xc6" + struct.pack("<IIIIIIH", 30, 0, 0, 0, 30, 999999, 0))
    add("corrupt_eps.eps", "corrupt", "Document", 0, 0, 0, 0, "std", "DOS EPS bad TIFF length")
    bad_xmp = ('<x:xmpmeta><rdf:RDF><rdf:Description><xmp:Thumbnails><rdf:Alt><rdf:li>'
               '<xapGImg:image>!!!not-base64!!!</xapGImg:image></rdf:li></rdf:Alt></xmp:Thumbnails>'
               '</rdf:Description></rdf:RDF></x:xmpmeta>').encode()
    (out / "corrupt_indd.indd").write_bytes(b"INDD" + bad_xmp)
    add("corrupt_indd.indd", "corrupt", "Document", 0, 0, 0, 0, "std", "INDD invalid XMP base64")
    (out / "corrupt_xmp.ai").write_bytes(b"%!PS-Adobe-3.0 AI" + bad_xmp)
    add("corrupt_xmp.ai", "corrupt", "Document", 0, 0, 0, 0, "std", "AI non-PDF invalid XMP")
    (out / "empty.png").write_bytes(b"")
    add("empty.png", "corrupt", "Image", 0, 0, 0, 0, "std", "zero-byte image")
    # Huge PSD header claiming 30000x30000 with no data/composite: rejected quickly.
    huge = b"8BPS" + struct.pack(">H", 1) + b"\x00" * 6 + struct.pack(">HIIHH", 3, 30000, 30000, 8, 3)
    (out / "huge_psd.psd").write_bytes(huge + b"\x00" * 64)
    add("huge_psd.psd", "corrupt", "Document", 0, 0, 0, 0, "std", "huge dimensions header, no payload")
    (out / "skip.aep").write_bytes(b"RIFF\x00\x00\x00\x00AEPx")
    add("skip.aep", "corrupt", "Unsupported", 0, 0, 0, 0, "std", "AEP skipped/fallback")
    (out / "skip.prproj.prproj").write_bytes(b"PK\x03\x04broken")
    add("skip.prproj.prproj", "corrupt", "Unsupported", 0, 0, 0, 0, "std", "PRPROJ skipped/fallback")
    (out / "skip.xd").write_bytes(b"XD\0\0")
    add("skip.xd", "corrupt", "Unsupported", 0, 0, 0, 0, "std", "XD skipped/fallback")

    # ---- Office OOXML fixtures (native renderer; Office shell investigation) ----
    if docx:
        d = docx.Document()
        d.add_heading('Preview QA Heading', level=1)
        p = d.add_paragraph('This is a Word preview test paragraph with legible text. ')
        r = p.add_run('Bold run for emphasis.')
        r.bold = True
        tbl = d.add_table(rows=3, cols=2)
        data = [('Item', 'Value'), ('Alpha', '10'), ('Beta', '20')]
        for ri, (a, b) in enumerate(data):
            tbl.cell(ri, 0).text = a
            tbl.cell(ri, 1).text = b
        d.add_paragraph('Trailing summary line for verification.')
        d.save(out / 'sample.docx')
    if openpyxl:
        wb = openpyxl.Workbook()
        ws = wb.active
        ws.title = 'QA Sheet'
        ws['A1'] = 'Item'; ws['B1'] = 'Value'
        ws['A2'] = 'Alpha'; ws['B2'] = 10
        ws['A3'] = 'Beta'; ws['B3'] = 20
        ws['A4'] = 'Gamma'; ws['B4'] = 30
        ws.column_dimensions['A'].width = 22
        ws.column_dimensions['B'].width = 14
        wb.save(out / 'sample.xlsx')
    if Presentation:
        prs = Presentation()
        slide = prs.slides.add_slide(prs.slide_layouts[6])
        shp = slide.shapes.add_shape(MSO_SHAPE.RECTANGLE, PptInches(1), PptInches(1), PptInches(8), PptInches(1.5))
        shp.fill.solid(); shp.fill.fore_color.rgb = PptRGB(31, 78, 156)
        shp.line.fill.background()
        tf = shp.text_frame
        tf.text = 'Preview QA Slide'
        run = tf.paragraphs[0].runs[0]
        run.font.size = PptPt(36); run.font.bold = True; run.font.color.rgb = PptRGB(255, 255, 255)
        body = slide.shapes.add_shape(MSO_SHAPE.RECTANGLE, PptInches(1), PptInches(3), PptInches(8), PptInches(3))
        body.fill.solid(); body.fill.fore_color.rgb = PptRGB(231, 238, 247)
        body.line.fill.background()
        btf = body.text_frame
        btf.text = 'Native PPTX preview test body'
        brun = btf.paragraphs[0].runs[0]
        brun.font.size = PptPt(22); brun.font.color.rgb = PptRGB(27, 27, 27)
        prs.save(out / 'sample.pptx')
    add('sample.docx', 'required', 'Office', 350, 450, 800, 1000, 'std',
        'native OOXML docx heading/paragraph/table', samples='0.500,0.940,250,250,250', aspect=850 / 1100)
    add('sample.xlsx', 'required', 'Office', 350, 220, 700, 400, 'std',
        'native OOXML xlsx first sheet grid', samples='0.320,0.210,226,238,250;0.050,0.950,250,250,250', aspect=1.6)
    add('sample.pptx', 'required', 'Office', 350, 250, 700, 500, 'std',
        'native OOXML pptx first slide shapes/text',
        samples='0.860,0.310,31,78,156;0.860,0.760,231,238,247;0.050,0.950,250,250,250', aspect=4 / 3)
    for bad_office in ['corrupt_docx.docx', 'corrupt_xlsx.xlsx', 'corrupt_pptx.pptx']:
        (out / bad_office).write_bytes(b'PK\x03\x04broken-office-zip')
        add(bad_office, 'corrupt', 'Office', 0, 0, 0, 0, 'std', f'corrupt {bad_office} graceful fallback')

    # ---- ZIP archive listing fixtures (central directory only, no extraction) ----
    with zipfile.ZipFile(out / 'sample.zip', 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('folder/', b'')
        z.writestr('folder/nested.txt', b'Nested file content\n' * 8)
        z.writestr('folder/sub/', b'')
        z.writestr('folder/sub/deep.txt', b'Deep file content\n' * 12)
        z.writestr('readme.txt', b'Readme content for ZIP preview\n' * 4)
        z.writestr('notes.md', b'# Notes\nArchive listing preview fixture\n')
    with zipfile.ZipFile(out / 'sample.cbz', 'w', zipfile.ZIP_DEFLATED) as z:
        img_bytes = (ref / 'art_std.png').read_bytes()
        z.writestr('pages/page01.png', img_bytes)
        z.writestr('pages/page02.png', b'fake-png-payload-2')
    (out / 'sample.zipx').write_bytes((out / 'sample.zip').read_bytes())
    with zipfile.ZipFile(out / 'unicode_long.zip', 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('documentos/', b'')
        z.writestr('documentos/日本語ファイル名.txt', b'unicode name\n' * 4)
        z.writestr('documentos/' + ('long-filename-segment-' * 8) + 'end.txt', b'long name\n' * 4)
    with zipfile.ZipFile(out / 'empty.zip', 'w', zipfile.ZIP_DEFLATED):
        pass
    with zipfile.ZipFile(out / 'many.zip', 'w', zipfile.ZIP_DEFLATED) as z:
        for sec in range(10):
            z.writestr(f'section{sec:02d}/', b'')
            for f in range(13):
                z.writestr(f'section{sec:02d}/file{f:03d}.txt', f'section {sec} file {f}\n'.encode())
    # Encrypted-flag listing fixture (stored entries, one flagged bit0; never extracted).
    def stored_zip(entries):
        body = bytearray()
        central = bytearray()
        for name, data, enc, isdir in entries:
            nb = name.encode('utf-8')
            flags = 0x0800 | (0x0001 if enc else 0)
            off = len(body)
            crc = 0
            body += struct.pack('<IHHHHHIIIHH', 0x04034b50, 20, flags, 0, 0, 0, crc, len(data), len(data), len(nb), 0) + nb + data
            central += struct.pack('<IHHHHHHIIIHHHHHII', 0x02014b50, 20, 20, flags, 0, 0, 0, crc, len(data), len(data), len(nb), 0, 0, 0, 0, 0x80 if isdir else 0, off) + nb
        cdoff = len(body)
        outb = body + central
        cnt = len(entries)
        outb += struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, cnt, cnt, len(central), cdoff, 0)
        return bytes(outb)
    (out / 'encrypted.zip').write_bytes(stored_zip([
        ('secret.txt', b'secret payload', True, False),
        ('public.txt', b'public payload', False, False),
        ('folder/', b'', False, True),
    ]))
    # ZIP64 fixture via Python's force_zip64 entry writer, if available.
    try:
        with zipfile.ZipFile(out / 'zip64.zip', 'w', zipfile.ZIP_DEFLATED, allowZip64=True) as z:
            zi = zipfile.ZipInfo('zip64.txt')
            zi.compress_type = zipfile.ZIP_DEFLATED
            with z.open(zi, 'w', force_zip64=True) as w:
                w.write(b'zip64 content listing fixture\n' * 8)
    except Exception:
        (out / 'zip64.zip').write_bytes((out / 'sample.zip').read_bytes())
    (out / 'corrupt_zip.zip').write_bytes(b'PK\x03\x04' + b'\x00' * 40)
    for zname, notes, counts in [
        ('sample.zip', 'nested folders + files central listing', '6/4/2'),
        ('sample.cbz', 'comic/mixed zip listing', '2/2/0'),
        ('sample.zipx', 'zipx extension central listing', '6/4/2'),
        ('unicode_long.zip', 'UTF-8 unicode and long names ellipsis', '3/2/1'),
        ('many.zip', '140 entries rows capped +N more', '140/130/10'),
        ('encrypted.zip', 'encrypted flag listed (not extracted)', '3/2/1'),
        ('empty.zip', 'empty archive message', '0/0/0'),
        ('zip64.zip', 'ZIP64 central directory/extra', '1/1/0'),
    ]:
        add(zname, 'required', 'Archive', 0, 0, 0, 0, 'std', notes, samples='', aspect=0)
    add('corrupt_zip.zip', 'corrupt', 'Archive', 0, 0, 0, 0, 'std', 'corrupt ZIP graceful message', samples='', aspect=0)

    write_manifest(out, rows)
    print(f"PREVIEW_FIXTURES dir={out} rows={len(rows)}")
    for p in sorted(out.iterdir()):
        if p.is_file() and p.name != "manifest.tsv":
            print(f"  {p.name} {p.stat().st_size}")


if __name__ == "__main__":
    main()
