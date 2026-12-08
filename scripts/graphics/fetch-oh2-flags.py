#!/usr/bin/env python3
"""One-off fetch of the oh2 pack's country flags (OH2 pack Plan 2, Task 2). Kept for provenance.

Downloads https://flagcdn.com/h40/<code>.png (flagpedia.net's CDN; national flags are public domain) for the
125 shipped codes into a fresh temporary directory, checks each file is a PNG of a sane size, and writes
native/resources/graphics-packs/oh2/assets/<sha256>.png plus scripts/graphics/oh2-flags.json (code -> sha256),
which generate-style-packs.py reads to declare the assets. The code list is GraphicsQuestionFlags.ShippedCodes
(native-shell/CoreVideoPro.MediaCore/Services/GraphicsQuestionFlags.cs), in the same order; the C# test
PackFlagsMatchTheShellTable checks the two agree. Run from the repo root:

    python scripts/graphics/fetch-oh2-flags.py

The downloads are untrusted data: they are only read as bytes, never executed or decoded here.
"""
import hashlib
import json
import os
import shutil
import sys
import tempfile
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
ASSETS = os.path.join(ROOT, 'native', 'resources', 'graphics-packs', 'oh2', 'assets')
MAP = os.path.join(ROOT, 'scripts', 'graphics', 'oh2-flags.json')
URL = 'https://flagcdn.com/h40/{}.png'
PNG = b'\x89PNG\r\n\x1a\n'
MAX_BYTES = 20 * 1024            # one flag
MAX_TOTAL = 2 * 1024 * 1024      # the pack lint's asset budget
CODES = ('us ca mx gt bz sv hn ni cr pa cu jm ht do bs bb tt ag dm gd kn lc vc co ve ec pe bo br py uy ar cl gy sr pr '
         'gb ie fr de nl be lu ch at it es pt dk no se fi is ee lv lt pl cz sk hu si hr ba rs me mk al gr bg ro md ua by '
         'ru mt cy li mc sm ad va au nz fj pg cn jp kr in pk bd id ph vn th my sg tw hk il tr sa ae qa kw ir iq lk np kz '
         'ng za eg ke gh et ma dz tn tz ug zw ge am az').split()


def main():
    assert len(CODES) == 125 and len(set(CODES)) == 125, len(CODES)
    scratch = tempfile.mkdtemp(prefix='oh2-flags-')
    try:
        digests, total = {}, 0
        for code in CODES:
            path = os.path.join(scratch, code + '.png')
            request = urllib.request.Request(URL.format(code), headers={'User-Agent': 'CoreVideoPro pack generator'})
            with urllib.request.urlopen(request, timeout=30) as response:
                data = response.read(MAX_BYTES + 1)
            if len(data) > MAX_BYTES or not data.startswith(PNG):
                raise SystemExit('%s: not a PNG under %d bytes (%d bytes)' % (code, MAX_BYTES, len(data)))
            with open(path, 'wb') as f:
                f.write(data)
            digests[code] = hashlib.sha256(data).hexdigest()
            total += len(data)
        if len(set(digests.values())) != len(digests):
            raise SystemExit('two flags have the same bytes: each asset file must be unique')
        if total > MAX_TOTAL:
            raise SystemExit('%d bytes of flags: over the 2 MB pack asset budget' % total)
        if os.path.isdir(ASSETS):
            shutil.rmtree(ASSETS)
        os.makedirs(ASSETS)
        for code in CODES:
            shutil.copyfile(os.path.join(scratch, code + '.png'), os.path.join(ASSETS, digests[code] + '.png'))
        with open(MAP, 'w', encoding='utf-8', newline='\n') as f:
            f.write(json.dumps({code: digests[code] for code in CODES}, indent=1) + '\n')
        print(len(CODES), 'flags,', total, 'bytes')
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
