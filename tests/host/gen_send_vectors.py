"""Phone 18s: sample files with metadata for test_sg_send (no personal data).

usage: python gen_send_vectors.py OUTDIR

  photo_gps.jpg   640x480 baseline JPEG: EXIF (make, model, date taken,
                  software, artist, GPS 51.61 N 7.20 E, orientation 6),
                  an XMP packet and a comment
  photo_text.png  320x240 PNG with tEXt (Author, Software) and eXIf
  video_loc.mov   1 s 160x120 H.264 (QuickTime) with location (udta/xyz),
                  title, make, model, creation time and encoder (moov at
                  the end, as ffmpeg writes it)
  video_fast.mp4  the same as MP4, moov first, the tags as mdta keys
  audio_tags.mp3  1 s sine with ID3v2.3 (artist, title, album, date) and
                  an ID3v1 trailer
  doc_author.docx a minimal DOCX with creator, last modified by, company,
                  application and dates
  doc_author.pdf  a minimal PDF with /Author and /Producer
  note.txt        plain text

The MP4 and MP3 files need ffmpeg (they are committed, so the tests do not).
"""
import io
import os
import subprocess
import sys
import zipfile

from PIL import Image

out = sys.argv[1]
os.makedirs(out, exist_ok=True)


def scene(w, h):
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = ((x * 255) // w, (y * 255) // h, ((x ^ y) * 3) & 255)
    return im


def jpeg():
    im = scene(640, 480)
    ex = Image.Exif()
    ex[0x010F] = 'TestMake'
    ex[0x0110] = 'TestModel X1'
    ex[0x0131] = 'TestSoft 1.0'
    ex[0x013B] = 'Test Artist'
    ex[0x0112] = 6
    exif_ifd = {0x9003: '2026:12:08 18:42:00', 0xA431: 'SN12345'}
    ex[0x8769] = exif_ifd
    gps = {1: 'N', 2: (51.0, 36.0, 36.0), 3: 'E', 4: (7.0, 12.0, 0.0)}
    ex[0x8825] = gps
    buf = io.BytesIO()
    im.save(buf, 'JPEG', quality=85, exif=ex.tobytes(), comment=b'a test comment')
    data = bytearray(buf.getvalue())
    # an XMP packet after SOI
    xmp = (b'http://ns.adobe.com/xap/1.0/\x00'
           b'<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
           b'<rdf:Description xmlns:xmp="http://ns.adobe.com/xap/1.0/" xmp:CreatorTool="TestSoft"/>'
           b'</rdf:RDF></x:xmpmeta>')
    seg = b'\xff\xe1' + (len(xmp) + 2).to_bytes(2, 'big') + xmp
    data[2:2] = seg
    open(os.path.join(out, 'photo_gps.jpg'), 'wb').write(data)


def png():
    from PIL import PngImagePlugin
    im = scene(320, 240)
    info = PngImagePlugin.PngInfo()
    info.add_text('Author', 'Test Author')
    info.add_text('Software', 'TestSoft 2.0')
    ex = Image.Exif()
    ex[0x010F] = 'TestMake'
    im.save(os.path.join(out, 'photo_text.png'), 'PNG', pnginfo=info, exif=ex.tobytes())


def ff(args, name):
    subprocess.run(['ffmpeg', '-y', '-loglevel', 'error'] + args + [os.path.join(out, name)], check=True)


def media():
    common = ['-f', 'lavfi', '-i', 'testsrc=duration=1:size=160x120:rate=10', '-c:v', 'libx264', '-pix_fmt',
              'yuv420p', '-metadata', 'location=+51.6100+007.2000/', '-metadata', 'title=Test title',
              '-metadata', 'creation_time=2026-12-08T18:42:00Z', '-metadata', 'make=TestMake',
              '-metadata', 'model=TestModel']
    # QuickTime: the location as udta/\u00a9xyz (the mp4 muxer leaves it out)
    ff(common + ['-f', 'mov'], 'video_loc.mov')
    # MP4, moov first, the tags as mdta keys (location among them)
    ff(common + ['-movflags', '+faststart+use_metadata_tags'], 'video_fast.mp4')
    ff(['-f', 'lavfi', '-i', 'sine=frequency=440:duration=1', '-c:a', 'libmp3lame', '-b:a', '64k',
        '-id3v2_version', '3', '-write_id3v1', '1', '-metadata', 'artist=Test Artist', '-metadata',
        'title=Test Song', '-metadata', 'album=Test Album', '-metadata', 'date=2026'], 'audio_tags.mp3')


def docx():
    ct = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
          '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
          '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
          '<Default Extension="xml" ContentType="application/xml"/>'
          '<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.'
          'wordprocessingml.document.main+xml"/>'
          '<Override PartName="/docProps/core.xml" ContentType="application/vnd.openxmlformats-package.'
          'core-properties+xml"/>'
          '<Override PartName="/docProps/app.xml" ContentType="application/vnd.openxmlformats-officedocument.'
          'extended-properties+xml"/></Types>')
    rels = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/'
            'officeDocument" Target="word/document.xml"/></Relationships>')
    core = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
            '<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties"'
            ' xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:dcterms="http://purl.org/dc/terms/"'
            ' xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">'
            '<dc:creator>Test Author</dc:creator><cp:lastModifiedBy>Test Editor</cp:lastModifiedBy>'
            '<dcterms:created xsi:type="dcterms:W3CDTF">2026-12-08T18:42:00Z</dcterms:created>'
            '<dcterms:modified xsi:type="dcterms:W3CDTF">2026-12-09T08:00:00Z</dcterms:modified>'
            '</cp:coreProperties>')
    app = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
           '<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties">'
           '<Application>TestWord</Application><Company>Test Company</Company></Properties>')
    doc = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
           '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r>'
           '<w:t>The body text stays.</w:t></w:r></w:p></w:body></w:document>')
    with zipfile.ZipFile(os.path.join(out, 'doc_author.docx'), 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in (('[Content_Types].xml', ct), ('_rels/.rels', rels), ('docProps/core.xml', core),
                           ('docProps/app.xml', app), ('word/document.xml', doc)):
            zi = zipfile.ZipInfo(name, date_time=(2026, 12, 8, 18, 42, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, data)


def pdf():
    body = (b'%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n'
            b'2 0 obj<</Type/Pages/Kids[]/Count 0>>endobj\n'
            b'3 0 obj<</Author(Test Author)/Producer(TestPDF)/CreationDate(D:20261208184200Z)>>endobj\n'
            b'trailer<</Root 1 0 R/Info 3 0 R>>\n%%EOF\n')
    open(os.path.join(out, 'doc_author.pdf'), 'wb').write(body)


jpeg()
png()
docx()
pdf()
open(os.path.join(out, 'note.txt'), 'w', newline='\n').write('A plain note.\nNothing identifying in it.\n')
if len(sys.argv) < 3 or sys.argv[2] != '--no-media':
    media()
