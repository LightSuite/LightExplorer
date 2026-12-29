#!/usr/bin/env python3
"""Dev-only synthetic fixture tree for the LightExplorer micro benchmark.

Creates a neutral tree under build/qa/bench/fixtures (or --out) with folder
types used by scripts/bench.ps1: empty, few, many-300, many-1500, photos,
audio, videos, documents, archives, links, folders, deep and mixed.
Never touches the user's real folders or profile. Requires only Python stdlib;
Pillow makes real photos and ffmpeg makes tiny tagged audio/video clips when
available (fallback placeholders are written otherwise).
"""
import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import time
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
    default=str(Path(__file__).resolve().parent.parent / 'build' / 'qa' / 'bench' / 'fixtures'),
    help='output fixture directory (default: build\\qa\\bench\\fixtures)',
)
args = parser.parse_args()

ROOT = os.path.abspath(args.out)
if os.path.isdir(ROOT) and (
    os.path.dirname(ROOT) == ROOT
    or os.path.abspath(ROOT) == os.path.abspath(os.path.expanduser('~'))
):
    raise SystemExit('refusing to clear unsafe output path: ' + ROOT)
if os.path.exists(ROOT):
    shutil.rmtree(ROOT, ignore_errors=True)
os.makedirs(ROOT)

SYSROOT = os.environ.get('SystemRoot', r'C:\Windows')
HAVE_FFMPEG = shutil.which('ffmpeg') is not None
PDF = (b'%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n'
       b'2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n'
       b'3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 300 200]>>endobj\n'
       b'trailer<</Root 1 0 R>>\n%%EOF\n')
started = time.time()


def d(*parts):
    p = os.path.join(ROOT, *parts)
    os.makedirs(p, exist_ok=True)
    return p


def fallback_png(path, w, h, rgb):
    r, g, b = rgb[:3]
    raw = (b'\x00' + bytes([r, g, b]) * w) * h

    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 1)) + chunk(b'IEND', b'')
    with open(path, 'wb') as f:
        f.write(png)


def photo(path, w, h, hue, label='fixture'):
    rgb = ((40 + hue) % 200, (70 + hue * 3) % 180, (120 + hue) % 200)
    if not HAVE_PIL:
        fallback_png(path, w, h, rgb)
        return
    im = Image.new('RGB', (w, h), rgb)
    dr = ImageDraw.Draw(im)
    for i in range(3):
        x0 = 20 + i * w // 4
        dr.ellipse((x0, 20 + (hue + i * 31) % max(1, h // 2), x0 + w // 4, h - 20), outline=(235, 220, 120), width=4)
    dr.text((12, 10), label, fill=(255, 255, 255))
    im.save(path, quality=82)


def text(path, body='fixture\n'):
    with open(path, 'w', encoding='utf-8') as f:
        f.write(body)


def zipfile_at(path, entries=2):
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for i in range(entries):
            z.writestr(f'entry-{i}.txt', f'fixture entry {i}\n')


# 1. empty / few -------------------------------------------------------------
d('empty')
few = d('few')
for i in range(4):
    text(os.path.join(few, f'note-{i}.txt'), f'note {i}\n')
for i in range(2):
    photo(os.path.join(few, f'photo-{i}.jpg'), 320, 240, i * 60)
with open(os.path.join(few, 'doc.pdf'), 'wb') as f:
    f.write(PDF)
zipfile_at(os.path.join(few, 'bundle.zip'), 2)
text(os.path.join(few, 'page.html'), '<html><body>fixture</body></html>\n')
d('few', 'Subfolder')
text(os.path.join(few, 'Subfolder', 'inside.txt'), 'inside\n')

# 2. many-300 / many-1500 ----------------------------------------------------
def many(name, count, folders, photo_every):
    root = d(name)
    exts = ['.txt', '.md', '.json', '.csv', '.log', '.pdf', '.zip']
    for i in range(count):
        base = f'item-{i:05d}'
        if i % photo_every == 0:
            p = os.path.join(root, base + ('.jpg' if (i // photo_every) % 2 == 0 else '.png'))
            if HAVE_PIL and p.endswith('.jpg'):
                photo(p, 160, 120, (i * 17) % 360, base)
            else:
                fallback_png(p, 120, 90, ((i * 17) % 255, (i * 29) % 255, (i * 43) % 255))
        elif i % 13 == 0:
            with open(os.path.join(root, base + '.pdf'), 'wb') as f:
                f.write(PDF)
        elif i % 11 == 0:
            zipfile_at(os.path.join(root, base + '.zip'), 1)
        else:
            text(os.path.join(root, base + exts[i % len(exts)]), f'file {i}\n')
    for j in range(folders):
        sub = d(name, f'folder-{j:02d}')
        text(os.path.join(sub, f'child-{j}.txt'), f'child {j}\n')
        if j % 4 == 0:
            photo(os.path.join(sub, 'cover.jpg'), 320, 240, j * 25, 'cover')


many('many-300', 300, 10, 10)
many('many-1500', 1500, 12, 25)

# 3. photos ------------------------------------------------------------------
ph = d('photos')
for i in range(32):
    photo(os.path.join(ph, f'photo-{i:02d}.jpg'), 800, 600, (i * 23) % 360, f'photo {i}')
for a in range(2):
    album = d('photos', f'Album {a + 1}')
    for i in range(4):
        photo(os.path.join(album, f'img-{i}.jpg'), 600, 450, (a * 90 + i * 30) % 360, f'album {a}-{i}')

# 4. audio -------------------------------------------------------------------
mu = d('audio')
cover = os.path.join(ROOT, '_cover.jpg')
photo(cover, 300, 300, 40, 'cover')
tmp_wav = os.path.join(ROOT, '_tone.wav')


def write_wav(path, freq=330, seconds=0.2, rate=8000):
    import wave
    with wave.open(path, 'w') as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        n = int(seconds * rate)
        frames = bytearray()
        for i in range(n):
            v = int(10000 * math.sin(2 * math.pi * freq * i / rate))
            frames += struct.pack('<hh', v, v)
        w.writeframes(bytes(frames))


if HAVE_FFMPEG:
    try:
        subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-f', 'lavfi', '-i', 'sine=frequency=330:duration=0.3',
                        '-ar', '44100', tmp_wav], check=True, capture_output=True)
    except Exception:
        HAVE_FFMPEG = False
for i, ext in enumerate(['mp3', 'mp3', 'm4a', 'flac', 'ogg', 'mp3']):
    out = os.path.join(mu, f'{i + 1:02d} - Track {i + 1}.{ext}')
    if not HAVE_FFMPEG:
        write_wav(out, 220 + i * 40)
        continue
    cmd = ['ffmpeg', '-y', '-loglevel', 'error', '-i', tmp_wav]
    if ext in ('mp3', 'm4a'):
        cmd += ['-i', cover]
    cmd += ['-metadata', f'title=Track {i + 1}', '-metadata', 'artist=Fixture', '-metadata', 'album=Bench']
    if ext == 'mp3':
        cmd += ['-map', '0:a', '-map', '1:v', '-c:a', 'libmp3lame', '-b:a', '64k', '-c:v', 'mjpeg',
                '-id3v2_version', '3', '-metadata:s:v', 'title=Album cover', '-metadata:s:v', 'comment=Cover (front)']
    elif ext == 'm4a':
        cmd += ['-map', '0:a', '-map', '1:v', '-c:a', 'aac', '-b:a', '64k', '-c:v', 'mjpeg',
                '-disposition:v', 'attached_pic']
    elif ext == 'flac':
        cmd += ['-c:a', 'flac']
    elif ext == 'ogg':
        cmd += ['-c:a', 'libvorbis', '-b:a', '64k']
    cmd += [out]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        write_wav(out, 220 + i * 40)
write_wav(os.path.join(mu, '07 - Raw Tone.wav'), 523)
shutil.copyfile(cover, os.path.join(mu, 'folder.jpg'))
album = d('audio', 'Album - Bench Nights')
for i in range(2):
    src = os.path.join(mu, f'{i + 1:02d} - Track {i + 1}.mp3')
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(album, f'track-{i + 1}.mp3'))
    else:
        write_wav(os.path.join(album, f'track-{i + 1}.wav'), 300 + i * 50)
shutil.copyfile(cover, os.path.join(album, 'cover.jpg'))

# 5. videos ------------------------------------------------------------------
vi = d('videos')
for i in range(3):
    out = os.path.join(vi, f'clip-{i + 1}.mp4')
    ok = False
    if HAVE_FFMPEG:
        r = subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-f', 'lavfi', '-i',
                            f'testsrc=duration=0.2:size=160x120:rate=5', '-c:v', 'mpeg4', '-q:v', '18', out],
                           capture_output=True)
        ok = r.returncode == 0
    if not ok:
        with open(out, 'wb') as f:
            f.write(b'\x00\x00\x00\x18ftypmp42' + b'\x00' * 64)

# 6. documents ---------------------------------------------------------------
doc = d('documents')
for name in ['Invoice-2026-001.pdf', 'contract-signed.pdf']:
    with open(os.path.join(doc, name), 'wb') as f:
        f.write(PDF)
text(os.path.join(doc, 'Meeting notes.txt'), 'Meeting notes\n- ship LightExplorer\n')
text(os.path.join(doc, 'README.md'), '# Project README\n\nDocumentation fixture.\n')
text(os.path.join(doc, 'expenses.csv'), 'date,item,amount\n2026-01-02,Hosting,1200\n')
text(os.path.join(doc, 'config.json'), '{"name":"fixture","items":[1,2,3]}\n')
text(os.path.join(doc, 'data.xml'), '<?xml version="1.0"?><root><item>1</item></root>')
text(os.path.join(doc, 'legacy.rtf'), r'{\rtf1\ansi {\b LightExplorer} RTF fixture}')
text(os.path.join(doc, 'system.log'), '2026-12-29 INFO fixture log line\n' * 20)
for name in ['Quarterly Report.docx', 'Budget 2026.xlsx', 'Roadmap.pptx']:
    zipfile_at(os.path.join(doc, name), 2)
d('documents', 'Archive')

# 7. archives ----------------------------------------------------------------
ar = d('archives')
for i in range(8):
    zipfile_at(os.path.join(ar, f'archive-{i:02d}.zip'), 1 + i % 3)

# 8. links / exes ------------------------------------------------------------
ln = d('links')
ps_lines = ['$ws = New-Object -ComObject WScript.Shell']
lnk_targets = [
    ('Notepad.lnk', os.path.join(SYSROOT, 'System32', 'notepad.exe'), ''),
    ('Calculator.lnk', os.path.join(SYSROOT, 'System32', 'calc.exe'), ''),
    ('Command Prompt.lnk', os.path.join(SYSROOT, 'System32', 'cmd.exe'), ''),
    ('PowerShell.lnk', os.path.join(SYSROOT, 'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe'), ''),
    ('Settings.lnk', os.path.join(SYSROOT, 'explorer.exe'), 'shell:Settings'),
    ('Paint.lnk', os.path.join(SYSROOT, 'System32', 'mspaint.exe'), ''),
]
for fname, target, cargs in lnk_targets:
    lnk = os.path.join(ln, fname).replace("'", "''")
    t = target.replace("'", "''")
    a = cargs.replace("'", "''")
    ps_lines.append(f"$s = $ws.CreateShortcut('{lnk}')")
    ps_lines.append(f"$s.TargetPath = '{t}'")
    if a:
        ps_lines.append(f"$s.Arguments = '{a}'")
    ps_lines.append('$s.Save()')
if shutil.which('powershell'):
    subprocess.run(['powershell', '-NoProfile', '-Command', '; '.join(ps_lines)], capture_output=True)
for i, name in enumerate(['Open LightSuite on GitHub.url', 'local-site.url', 'docs.url']):
    text(os.path.join(ln, name), f'[InternetShortcut]\r\nURL=https://example.com/{i}\r\n')
for src, dst in [(os.path.join(SYSROOT, 'System32', 'notepad.exe'), 'notepad-copy.exe'),
                 (os.path.join(SYSROOT, 'System32', 'cmd.exe'), 'cmd-copy.exe')]:
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(ln, dst))
text(os.path.join(ln, 'run-me.bat'), '@echo off\r\necho hello\r\n')
text(os.path.join(ln, 'cleanup.cmd'), '@echo off\r\n')
text(os.path.join(ln, 'script.ps1'), 'Write-Host "hello"\n')

# 9. folders -----------------------------------------------------------------
fo = d('folders')
for i in range(12):
    sub = d('folders', f'Group {i + 1:02d}')
    text(os.path.join(sub, f'note-{i}.txt'), f'group {i}\n')
    if i % 3 == 0:
        photo(os.path.join(sub, 'cover.jpg'), 320, 240, i * 30, f'group {i}')
d('folders', 'Empty Folder')

# 10. deep -------------------------------------------------------------------
cur = ROOT
for lvl in range(1, 9):
    cur = os.path.join(cur, 'deep' if lvl == 1 else '', f'level-{lvl}')
    os.makedirs(cur, exist_ok=True)
    text(os.path.join(cur, f'note-{lvl}.txt'), f'level {lvl}\n')
    if lvl % 2 == 0:
        photo(os.path.join(cur, f'pic-{lvl}.jpg'), 320, 240, lvl * 35, f'level {lvl}')

# 11. mixed (main benchmark folder) -----------------------------------------
mx = d('mixed')
for i in range(12):
    sub = d('mixed', f'Folder {i + 1:02d}')
    for j in range(3):
        text(os.path.join(sub, f'f{j}.txt'), f'{i}-{j}\n')
    if i % 3 == 0:
        photo(os.path.join(sub, 'preview.jpg'), 320, 240, i * 25, 'preview')
for i in range(36):
    ext = '.jpg' if i % 2 == 0 else '.png'
    p = os.path.join(mx, f'image-{i:02d}{ext}')
    if ext == '.jpg' and HAVE_PIL:
        photo(p, 480, 360, (i * 19) % 360, f'img {i}')
    else:
        fallback_png(p, 160, 120, ((i * 31) % 255, (i * 47) % 255, (i * 61) % 255))
for i in range(6):
    src = os.path.join(mu, f'{i + 1:02d} - Track {i + 1}.' + ['mp3', 'mp3', 'm4a', 'flac', 'ogg', 'mp3'][i])
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(mx, f'audio-{i + 1:02d}' + os.path.splitext(src)[1]))
    else:
        write_wav(os.path.join(mx, f'audio-{i + 1:02d}.wav'), 220 + i * 30)
for i in range(3):
    src = os.path.join(vi, f'clip-{i + 1}.mp4')
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(mx, f'video-{i + 1}.mp4'))
for i in range(10):
    zipfile_at(os.path.join(mx, f'archive-{i:02d}.zip'), 1)
for i in range(20):
    with open(os.path.join(mx, f'doc-{i:02d}.pdf'), 'wb') as f:
        f.write(PDF)
for i in range(4):
    zipfile_at(os.path.join(mx, f'office-{i}.docx'), 2)
for i in range(6):
    name = os.path.basename(lnk_targets[i][0])
    src = os.path.join(ln, name)
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(mx, f'link-{i}' + os.path.splitext(name)[1]))
    text(os.path.join(mx, f'site-{i}.url'), f'[InternetShortcut]\r\nURL=https://example.com/{i}\r\n')
for i in range(2):
    src = os.path.join(ln, ['notepad-copy.exe', 'cmd-copy.exe'][i])
    if os.path.exists(src):
        shutil.copyfile(src, os.path.join(mx, ['tool-a.exe', 'tool-b.exe'][i]))
for i in range(120):
    ext = ['.txt', '.md', '.json', '.csv', '.log', '.xml'][i % 6]
    text(os.path.join(mx, f'note-{i:03d}{ext}'), f'mixed note {i}\n')
# Ensure the mixed root has files as well as folders.
assert any(os.path.isfile(os.path.join(mx, n)) for n in os.listdir(mx))

for tmp in (cover, tmp_wav):
    try:
        os.remove(tmp)
    except OSError:
        pass

print(f'BENCH_FIXTURES_OK root={ROOT} elapsed_ms={int((time.time() - started) * 1000)}')
for name in sorted(os.listdir(ROOT)):
    p = os.path.join(ROOT, name)
    if os.path.isdir(p):
        dirs = sum(len(ds) for _, ds, _ in os.walk(p))
        files = sum(len(fs) for _, _, fs in os.walk(p))
        print(f'  {name}: {dirs} dirs, {files} files')
