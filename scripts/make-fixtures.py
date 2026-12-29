#!/usr/bin/env python3
"""Dev-only reproducible LightExplorer fixture generator.

Creates a neutral tree under build/qa/fixtures (or --out) with real shortcuts,
photos/thumbnails, music files, documents, mixed hidden/unicode entries, deep
nesting, a 300-item folder, empty folders and folder-preview samples.

Optional dependencies: Pillow (photos/album covers), ffmpeg (tagged MP3/M4A/
FLAC/OGG), python-docx/openpyxl/python-pptx (real Office files; zip fallbacks
are written when missing). Without Pillow, simple PNG/BMP placeholders are
written; without ffmpeg, WAV data is stored under the audio fixture names.
Run from the repo root:  python scripts\\make-fixtures.py [--out <dir>]
"""
import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import wave
import zipfile
import zlib
from pathlib import Path

try:
    from PIL import Image, ImageDraw
    HAVE_PIL = True
except Exception:
    Image = None
    ImageDraw = None
    HAVE_PIL = False

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument(
    '--out',
    default=str(Path(__file__).resolve().parent.parent / 'build' / 'qa' / 'fixtures'),
    help='output fixture directory (default: build\\qa\\fixtures under the repo)',
)
args = parser.parse_args()

ROOT = os.path.abspath(args.out)
if os.path.isdir(ROOT) and (os.path.dirname(ROOT) == ROOT or os.path.abspath(ROOT) == os.path.abspath(os.path.expanduser('~'))):
    raise SystemExit('refusing to clear unsafe output path: ' + ROOT)
if os.path.exists(ROOT):
    subprocess.run(['attrib', '-r', '-h', '-s', os.path.join(ROOT, '*'), '/s', '/d'], capture_output=True)
    shutil.rmtree(ROOT, ignore_errors=True)
os.makedirs(ROOT)

REPO_ROOT = Path(__file__).resolve().parent.parent
SYSROOT = os.environ.get('SystemRoot', r'C:\Windows')
PROGRAM_FILES = os.environ.get('ProgramFiles', r'C:\Program Files')
HAVE_FFMPEG = shutil.which('ffmpeg') is not None
PDF = (b'%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n'
       b'2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n'
       b'3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 300 200]>>endobj\n'
       b'trailer<</Root 1 0 R>>\n%%EOF\n')


def d(*parts):
    p = os.path.join(ROOT, *parts)
    os.makedirs(p, exist_ok=True)
    return p


def set_attrib(path, flag):
    subprocess.run(['attrib', flag, path], capture_output=True, check=False)


def _fallback_png(path, size, rgb):
    w, h = size
    r, g, b = rgb[:3]
    row = b'\x00' + bytes([r, g, b]) * w
    raw = row * h

    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
    with open(path, 'wb') as f:
        f.write(png)


def _fallback_bmp(path, size, rgb):
    w, h = size
    r, g, b = rgb[:3]
    row = bytes([b, g, r]) * w
    pad = (-len(row)) % 4
    data = (row + b'\x00' * pad) * h
    hdr = struct.pack('<2sIHHI', b'BM', 54 + len(data), 0, 0, 54)
    info = struct.pack('<IiiHHIIiiII', 40, w, h, 1, 24, 0, len(data), 0, 0, 0, 0)
    with open(path, 'wb') as f:
        f.write(hdr + info + data)


def solid_image(path, size, rgb):
    if HAVE_PIL:
        Image.new('RGB', size, tuple(rgb[:3])).save(path)
    elif os.path.splitext(path)[1].lower() == '.bmp':
        _fallback_bmp(path, size, rgb)
    else:
        _fallback_png(path, size, rgb)


def make_photo(path, size, hue, label):
    w, h = size
    if not HAVE_PIL:
        rgb = (30 + hue % 150, 60 + (hue * 3) % 120, 140 - hue % 80)
        if path.lower().endswith('.bmp'):
            _fallback_bmp(path, size, rgb)
        else:
            _fallback_png(path, size, rgb)
        return None
    im = Image.new('RGB', (w, h), (30 + hue % 150, 60 + (hue * 3) % 120, 140 - hue % 80))
    dr = ImageDraw.Draw(im)
    for i in range(8):
        x0 = 30 + (i * w) // 12
        y0 = 30 + ((i * 37) % max(1, h // 2))
        x1 = min(w - 10, x0 + 140)
        y1 = min(h - 10, y0 + 130)
        if x1 - x0 > 8 and y1 - y0 > 8:
            dr.ellipse((x0, y0, x1, y1), outline=(220, 200, 90 + i * 8), width=4)
    dr.rectangle((20, 20, w - 20, h - 20), outline=(250, 250, 250), width=6)
    dr.text((46, h - 70), label, fill=(255, 255, 255))
    im.save(path, quality=88)
    return im


# 01 shortcuts (real .lnk + .url)
sh = d('01-shortcuts')
targets = [
    ('Notepad.lnk', os.path.join(SYSROOT, 'System32', 'notepad.exe'), '', ''),
    ('Calculator.lnk', os.path.join(SYSROOT, 'System32', 'calc.exe'), '', ''),
    ('Paint.lnk', os.path.join(SYSROOT, 'System32', 'mspaint.exe'), '', ''),
    ('Command Prompt.lnk', os.path.join(SYSROOT, 'System32', 'cmd.exe'), '', ''),
    ('PowerShell.lnk', os.path.join(SYSROOT, 'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe'), '', ''),
    ('Registry Editor.lnk', os.path.join(SYSROOT, 'regedit.exe'), '', ''),
    ('Snipping Tool.lnk', os.path.join(SYSROOT, 'System32', 'SnippingTool.exe'), '', ''),
    ('Settings.lnk', os.path.join(SYSROOT, 'explorer.exe'), 'shell:Settings', os.path.join(SYSROOT, 'System32', 'imageres.dll') + ',109'),
    ('GitHub LightSuite.lnk', 'https://github.com/LightSuite', '', ''),
    ('Documents folder.lnk', os.path.expanduser(r'~\Documents'), '', ''),
    ('Pictures folder.lnk', os.path.expanduser(r'~\Pictures'), '', ''),
]
for app_name in ('LightExplorer', 'LightTaskMgr', 'LightCleaner', 'LightAPO', 'LightMonitor', 'LightMusic', 'LightSuite'):
    exe = os.path.join(PROGRAM_FILES, app_name, app_name + '.exe')
    if os.path.exists(exe):
        targets.append((app_name + '.lnk', exe, '', ''))
repo_build_exe = str(REPO_ROOT / 'build' / 'LightExplorer.exe')
if os.path.exists(repo_build_exe):
    targets.append(('Shortcut to LightExplorer build.lnk', repo_build_exe, '', ''))

ps_lines = ['$ws = New-Object -ComObject WScript.Shell']
for fname, tgt, cargs, icon in targets:
    lnk = os.path.join(sh, fname).replace("'", "''")
    t = tgt.replace("'", "''")
    a = cargs.replace("'", "''")
    ic = icon.replace("'", "''")
    ps_lines.append(f"$s = $ws.CreateShortcut('{lnk}')")
    ps_lines.append(f"$s.TargetPath = '{t}'")
    if a:
        ps_lines.append(f"$s.Arguments = '{a}'")
    if ic:
        ps_lines.append(f"$s.IconLocation = '{ic}'")
    ps_lines.append('$s.Save()')
if shutil.which('powershell'):
    subprocess.run(['powershell', '-NoProfile', '-Command', '; '.join(ps_lines)], check=False, capture_output=True)
else:
    print('powershell not found: skipping .lnk generation')
with open(os.path.join(sh, 'Open LightSuite on GitHub.url'), 'w', encoding='utf-8') as f:
    f.write('[InternetShortcut]\r\nURL=https://github.com/LightSuite\r\nIconIndex=0\r\n')
with open(os.path.join(sh, 'local-site.url'), 'w', encoding='utf-8') as f:
    f.write('[InternetShortcut]\r\nURL=https://example.com/\r\n')

# 02 photos
ph = d('02-photos')
make_photo(os.path.join(ph, '01-sunset-hills.jpg'), (1200, 800), 10, 'sunset hills')
make_photo(os.path.join(ph, '02-lake-portrait.jpg'), (800, 1200), 60, 'lake portrait')
make_photo(os.path.join(ph, '03-forest.png'), (1000, 750), 110, 'forest png')
make_photo(os.path.join(ph, '04-city-night.jpg'), (1600, 900), 170, 'city night')
if HAVE_PIL:
    im = Image.new('RGBA', (640, 480), (0, 0, 0, 0))
    ImageDraw.Draw(im).ellipse((100, 60, 540, 420), fill=(40, 130, 220, 255))
    im.save(os.path.join(ph, '05-transparent-logo.png'))
    solid_bmp = Image.new('RGB', (400, 300), (230, 230, 240))
    ImageDraw.Draw(solid_bmp).rectangle((40, 40, 360, 260), outline=(200, 60, 60), width=8)
    solid_bmp.save(os.path.join(ph, '06-bitmap.bmp'))
    base = Image.new('RGB', (640, 480), (220, 90, 60))
    base.save(os.path.join(ph, '07-webp-image.webp'), format='WEBP')
    base.save(os.path.join(ph, '08-photo.gif'), format='GIF')
    base.save(os.path.join(ph, '09-tiff-scan.tiff'), format='TIFF')
else:
    solid_image(os.path.join(ph, '05-transparent-logo.png'), (640, 480), (40, 130, 220))
    solid_image(os.path.join(ph, '06-bitmap.bmp'), (400, 300), (230, 230, 240))
    solid_image(os.path.join(ph, '07-webp-image.webp'), (640, 480), (220, 90, 60))
    solid_image(os.path.join(ph, '08-photo.gif'), (640, 480), (220, 90, 60))
    solid_image(os.path.join(ph, '09-tiff-scan.tiff'), (640, 480), (220, 90, 60))
make_photo(os.path.join(ph, '10-beach-square.jpg'), (900, 900), 200, 'beach square')
album = d('02-photos', 'Vacation Album')
for i in range(1, 7):
    make_photo(os.path.join(album, f'barcelona-{i}.jpg'), (1100, 700 + i * 30), i * 25, f'album {i}')
make_photo(os.path.join(ph, '11-panorama.jpg'), (2400, 600), 130, 'panorama')
make_photo(os.path.join(ph, '12-tall-screenshot.png'), (500, 1600), 30, 'tall screenshot')

# 03 music
mu = d('03-music')
ar = d('03-music', 'Album - Neon Nights')


def tone_wav(path, freq, seconds=4.0, rate=44100):
    with wave.open(path, 'w') as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        frames = bytearray()
        for i in range(int(seconds * rate)):
            v = int(12000 * math.sin(2 * math.pi * freq * i / rate))
            frames += struct.pack('<hh', v, v)
        w.writeframes(bytes(frames))


tmp_wav = os.path.join(ROOT, '_tone.wav')
cover = os.path.join(ROOT, '_cover.jpg')
make_photo(cover, (500, 500), 40, 'album cover')
for i, (title, artist, albumname, freq) in enumerate([
    ('Midnight Drive', 'The Testers', 'Neon Nights', 220),
    ('Electric Dawn', 'The Testers', 'Neon Nights', 330),
    ('Slow Morning', 'Acoustic Demo', 'Coffee Sessions', 262),
    ('Blue Waves', 'Ocean Synth', 'Tides', 196),
    ('Paper Planes', 'Indie Band', 'Skyline', 294),
    ('Final Echo', 'The Testers', 'Neon Nights', 392),
]):
    ext = ['mp3', 'mp3', 'mp3', 'flac', 'm4a', 'ogg'][i]
    out = os.path.join(ar if i < 2 else mu, f'{i+1:02d} - {title}.{ext}')
    if not HAVE_FFMPEG:
        tone_wav(out, freq)
        continue
    tone_wav(tmp_wav, freq)
    cmd = ['ffmpeg', '-y', '-loglevel', 'error', '-i', tmp_wav]
    if ext in ('mp3', 'm4a'):
        cmd += ['-i', cover]
    cmd += ['-metadata', f'title={title}', '-metadata', f'artist={artist}', '-metadata', f'album={albumname}']
    if ext == 'mp3':
        cmd += ['-map', '0:a', '-map', '1:v', '-c:a', 'libmp3lame', '-b:a', '128k', '-c:v', 'mjpeg',
                '-id3v2_version', '3', '-metadata:s:v', 'title=Album cover', '-metadata:s:v', 'comment=Cover (front)']
    elif ext == 'm4a':
        cmd += ['-map', '0:a', '-map', '1:v', '-c:a', 'aac', '-b:a', '128k', '-c:v', 'mjpeg',
                '-disposition:v', 'attached_pic']
    elif ext == 'flac':
        cmd += ['-c:a', 'flac']
    elif ext == 'ogg':
        cmd += ['-c:a', 'libvorbis', '-b:a', '128k']
    cmd += [out]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print('ffmpeg fail', ext, r.stderr[:200])
        tone_wav(out, freq)
shutil.copyfile(cover, os.path.join(ar, 'cover.jpg'))
shutil.copyfile(cover, os.path.join(mu, 'folder.jpg'))
tone_wav(os.path.join(mu, '07 - Raw Tone.wav'), 523)
for f in (tmp_wav, cover):
    try:
        os.remove(f)
    except OSError:
        pass

# 04 documents
doc = d('04-documents')
try:
    import docx
    dd = docx.Document()
    dd.add_heading('Quarterly Report', 0)
    dd.add_paragraph('LightExplorer fixture document with real DOCX content.')
    dd.save(os.path.join(doc, 'Quarterly Report.docx'))
except Exception:
    with zipfile.ZipFile(os.path.join(doc, 'Quarterly Report.docx'), 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('[Content_Types].xml', '<?xml version="1.0" encoding="UTF-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>')
        z.writestr('_rels/.rels', '<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>')
        z.writestr('word/document.xml', '<?xml version="1.0" encoding="UTF-8"?><w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r><w:t>Quarterly Report</w:t></w:r></w:p></w:body></w:document>')
try:
    import openpyxl
    wb = openpyxl.Workbook()
    ws = wb.active
    ws.title = 'Budget'
    ws['A1'] = 'Item'
    ws['B1'] = 'Cost'
    ws['A2'] = 'Server'
    ws['B2'] = 1200
    wb.save(os.path.join(doc, 'Budget 2026.xlsx'))
except Exception:
    with zipfile.ZipFile(os.path.join(doc, 'Budget 2026.xlsx'), 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('[Content_Types].xml', '<?xml version="1.0" encoding="UTF-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/><Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/></Types>')
        z.writestr('_rels/.rels', '<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="xl/workbook.xml"/></Relationships>')
        z.writestr('xl/workbook.xml', '<?xml version="1.0" encoding="UTF-8"?><workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="Budget" sheetId="1" r:id="rId1"/></sheets></workbook>')
        z.writestr('xl/_rels/workbook.xml.rels', '<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/></Relationships>')
        z.writestr('xl/worksheets/sheet1.xml', '<?xml version="1.0" encoding="UTF-8"?><worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData><row r="1"><c r="A1" t="inlineStr"><is><t>Item</t></is></c><c r="B1" t="inlineStr"><is><t>Cost</t></is></c></row></sheetData></worksheet>')
try:
    import pptx
    pr = pptx.Presentation()
    s = pr.slides.add_slide(pr.slide_layouts[0])
    s.shapes.title.text = 'LightExplorer'
    s.placeholders[1].text = 'Native Win11 file manager'
    pr.save(os.path.join(doc, 'Roadmap.pptx'))
except Exception:
    with zipfile.ZipFile(os.path.join(doc, 'Roadmap.pptx'), 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('[Content_Types].xml', '<?xml version="1.0" encoding="UTF-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/><Override PartName="/ppt/presentation.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.presentation.main+xml"/><Override PartName="/ppt/slides/slide1.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.slide+xml"/></Types>')
        z.writestr('_rels/.rels', '<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="ppt/presentation.xml"/></Relationships>')
        z.writestr('ppt/presentation.xml', '<?xml version="1.0" encoding="UTF-8"?><p:presentation xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main"><p:sldIdLst><p:sldId id="256" r:id="rId1"/></p:sldIdLst></p:presentation>')
        z.writestr('ppt/_rels/presentation.xml.rels', '<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide" Target="slides/slide1.xml"/></Relationships>')
        z.writestr('ppt/slides/slide1.xml', '<?xml version="1.0" encoding="UTF-8"?><p:sld xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main"><p:cSld><p:spTree><p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr/></p:spTree></p:cSld></p:sld>')
with open(os.path.join(doc, 'Invoice-2026-001.pdf'), 'wb') as f:
    f.write(PDF)
with open(os.path.join(doc, 'contract-signed.pdf'), 'wb') as f:
    f.write(PDF)
with open(os.path.join(doc, 'Meeting notes.txt'), 'w', encoding='utf-8') as f:
    f.write('Meeting notes\n- ship LightExplorer\n- test icons\n')
with open(os.path.join(doc, 'README.md'), 'w', encoding='utf-8') as f:
    f.write('# Project README\n\nDocumentation fixture.\n')
with open(os.path.join(doc, 'expenses.csv'), 'w', encoding='utf-8') as f:
    f.write('date,item,amount\n2026-01-02,Hosting,1200\n')
with open(os.path.join(doc, 'config.json'), 'w', encoding='utf-8') as f:
    f.write('{"name":"fixture","items":[1,2,3]}\n')
with open(os.path.join(doc, 'legacy.rtf'), 'w', encoding='utf-8') as f:
    f.write(r'{\rtf1\ansi {\b LightExplorer} RTF fixture}')
with open(os.path.join(doc, 'data.xml'), 'w', encoding='utf-8') as f:
    f.write('<?xml version="1.0"?><root><item>1</item></root>')
with open(os.path.join(doc, 'old-notes.one'), 'wb') as f:
    f.write(b'not a real one note file')
with open(os.path.join(doc, 'system.log'), 'w', encoding='utf-8') as f:
    f.write('2026-12-29 INFO fixture log line\n' * 30)
docsub = d('04-documents', 'Archive')
with open(os.path.join(docsub, '2019 letter.txt'), 'w') as f:
    f.write('old letter\n')

# 05 mixed
mx = d('05-mixed')
for name, text in [
    ('notes.txt', 'mixed notes\n'), ('README.md', '# mixed\n'), ('config.ini', '[main]\nvalue=1\n'),
    ('settings.json', '{"x": 1}'), ('data.csv', 'a,b\n1,2\n'), ('script.ps1', 'Write-Host "hello"\n'),
    ('run-me.bat', '@echo off\r\necho hello\r\n'), ('cleanup.cmd', '@echo off\r\n'),
]:
    with open(os.path.join(mx, name), 'w', encoding='utf-8') as f:
        f.write(text)
with zipfile.ZipFile(os.path.join(mx, 'archive.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
    z.writestr('readme.txt', 'inside archive\n')
    z.writestr('folder/data.txt', 'nested\n')
for src, dst in [(os.path.join(SYSROOT, 'System32', 'notepad.exe'), 'notepad-copy.exe'),
                 (os.path.join(SYSROOT, 'System32', 'version.dll'), 'sample-library.dll')]:
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(mx, dst))
open(os.path.join(mx, 'empty-file.txt'), 'wb').close()
with open(os.path.join(mx, 'long-file-name-' + 'x' * 120 + '.txt'), 'w') as f:
    f.write('long name\n')
with open(os.path.join(mx, 'año-nuevo-ñandú-中文-日本語.txt'), 'w', encoding='utf-8') as f:
    f.write('unicode\n')
hidden_file = os.path.join(mx, 'secret hidden file.txt')
with open(hidden_file, 'w') as f:
    f.write('hidden\n')
set_attrib(hidden_file, '+h')
readonly_file = os.path.join(mx, 'read-only-file.txt')
with open(readonly_file, 'w') as f:
    f.write('readonly\n')
set_attrib(readonly_file, '+r')
for fname, dst in [('Notepad.lnk', 'Notepad shortcut.lnk'), ('Open LightSuite on GitHub.url', 'GitHub.url')]:
    src = os.path.join(sh, fname)
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(mx, dst))
make_photo(os.path.join(mx, 'photo-mixed.jpg'), (900, 600), 75, 'mixed photo')
sub = d('05-mixed', 'Subfolder with items')
make_photo(os.path.join(sub, 'nested-photo.jpg'), (800, 800), 140, 'nested')
with open(os.path.join(sub, 'nested-doc.txt'), 'w') as f:
    f.write('nested doc\n')
d('05-mixed', 'Empty subfolder')

# 06 nested deep
cur = d('06-deep')
for lvl in range(1, 7):
    cur = os.path.join(cur, f'level-{lvl}')
    os.makedirs(cur, exist_ok=True)
    with open(os.path.join(cur, f'note-{lvl}.txt'), 'w') as f:
        f.write(f'level {lvl}\n')
    make_photo(os.path.join(cur, f'pic-{lvl}.jpg'), (500, 350), lvl * 35, f'level {lvl}')

# 07 many (virtualization stress)
many = d('07-many', '300 mixed items')
for i in range(300):
    ext = ['.txt', '.jpg', '.md', '.pdf', '.zip', '.csv'][i % 6]
    p = os.path.join(many, f'item-{i:03d}{ext}')
    if ext == '.jpg':
        solid_image(p, (160, 120), ((i * 17) % 255, (i * 29) % 255, (i * 43) % 255))
    elif ext == '.pdf':
        with open(p, 'wb') as f:
            f.write(PDF)
    elif ext == '.zip':
        with zipfile.ZipFile(p, 'w') as z:
            z.writestr('a.txt', f'zip {i}\n')
    else:
        with open(p, 'w', encoding='utf-8') as f:
            f.write(f'file {i}\n')
for i in range(20):
    fd = d('07-many', f'folder-{i:02d}')
    for j in range(3):
        with open(os.path.join(fd, f'f{j}.txt'), 'w') as f:
            f.write(f'{i}-{j}\n')

# 08 empty
d('08-empty', 'completely empty folder')

# 09 hidden
h = d('09-hidden')
hfile = os.path.join(h, 'hidden-file.txt')
with open(hfile, 'w') as f:
    f.write('h\n')
set_attrib(hfile, '+h')
hdir = d('09-hidden', 'Hidden folder')
with open(os.path.join(hdir, 'inside.txt'), 'w') as f:
    f.write('inside\n')
set_attrib(hdir, '+h')
with open(os.path.join(h, 'normal.txt'), 'w') as f:
    f.write('normal\n')

# 10 folder previews
pf = d('10-folder-previews')
make_photo(os.path.join(pf, 'cover.jpg'), (500, 500), 20, 'folder preview')
fol = d('10-folder-previews', 'Photo Folder')
for i in range(4):
    make_photo(os.path.join(fol, f'img{i}.jpg'), (700, 500), i * 50, f'img {i}')
foldoc = d('10-folder-previews', 'Documents Folder')
for i in range(3):
    with open(os.path.join(foldoc, f'doc{i}.pdf'), 'wb') as f:
        f.write(PDF)
foldoc2 = d('10-folder-previews', 'Mixed Folder')
with open(os.path.join(foldoc2, 'a.txt'), 'w') as f:
    f.write('a\n')
make_photo(os.path.join(foldoc2, 'b.jpg'), (600, 400), 90, 'b')
notepad_src = os.path.join(SYSROOT, 'System32', 'notepad.exe')
if os.path.exists(notepad_src):
    shutil.copyfile(notepad_src, os.path.join(foldoc2, 'app.exe'))
d('10-folder-previews', 'Plain Empty Folder')

print('fixtures created under', ROOT)
for root, dirs, files in os.walk(ROOT):
    depth = root[len(ROOT):].count(os.sep)
    if depth <= 1:
        print(root[len(ROOT) + 1:] or '.', '->', len(dirs), 'dirs,', len(files), 'files')
