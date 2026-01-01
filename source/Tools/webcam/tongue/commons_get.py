"""Freely licensed photos of people with the tongue out from Wikimedia Commons' categories, for the UNTOUCHED TEST (never training).
One request at a time, slowly, obeying Retry-After. python -I commons_get.py"""
import sys as _s, pathlib as _p; _s.path.insert(0, str(_p.Path(__file__).resolve().parent)); from paths import *
import json, time, urllib.request, urllib.parse, urllib.error, re, sys
from pathlib import Path
W = (WORK / 'commons'); (W / 'img').mkdir(parents=True, exist_ok=True)
H = {'User-Agent': 'tongue-research-client/1.0 (offline study; low rate)'}; strikes = 0
def fetch(u, pause):
    global strikes
    for k in range(6):
        try:
            b = urllib.request.urlopen(urllib.request.Request(u, headers=H), timeout=60).read(); time.sleep(pause); return b
        except urllib.error.HTTPError as e:
            if e.code in (429, 503):
                strikes += 1; w = int(e.headers.get('Retry-After') or 0) if (e.headers.get('Retry-After') or '0').isdigit() else 0
                print('told to wait', e.code, w, flush=True)
                if strikes > 8: print('stopping: too many refusals', flush=True); sys.exit(3)
                time.sleep(max(60, w)); continue
            print('http', e.code, u[:120], flush=True); return None
        except Exception as e: print('error', str(e)[:80], flush=True); time.sleep(20)
    return None
def api(**q):
    q.update(format='json', maxlag='5'); b = fetch('https://commons.wikimedia.org/w/api.php?' + urllib.parse.urlencode(q), 6)
    return json.loads(b) if b else {}
f = W / 'files.json'; F = json.load(open(f)) if f.exists() else {}
if not F:
    todo = ['Category:People sticking out the tongue', 'Category:Rolling the tongue', 'Category:Blowing a raspberry']; seen = set()
    while todo and len(seen) < 60:
        c = todo.pop(0)
        if c in seen: continue
        seen.add(c)
        r = api(action='query', list='categorymembers', cmtitle=c, cmtype='subcat', cmlimit='200')
        for m in r.get('query', {}).get('categorymembers', []): todo.append(m['title'])
        cont = {}; n = 0
        while True:
            r = api(action='query', generator='categorymembers', gcmtitle=c, gcmtype='file', gcmlimit='50', prop='imageinfo', iiprop='url|size|mime|extmetadata', iiurlwidth='1280',
                    iiextmetadatafilter='LicenseShortName|Artist', **cont)
            for pg in r.get('query', {}).get('pages', {}).values():
                i = (pg.get('imageinfo') or [{}])[0]; e = i.get('extmetadata', {})
                F[str(pg['pageid'])] = dict(title=pg['title'], mime=i.get('mime'), url=i.get('url'), thumb=i.get('thumburl'), w=i.get('width'), h=i.get('height'), cat=c,
                    lic=e.get('LicenseShortName', {}).get('value'), by=re.sub('<[^>]+>', '', e.get('Artist', {}).get('value', ''))[:80]); n += 1
            cont = r.get('continue') or {}
            if not cont: break
        print(ascii(c), n, flush=True); json.dump(F, open(f, 'w'))
print('files', len(F), flush=True); n = 0
for k, v in F.items():
    if v['mime'] not in ('image/jpeg', 'image/png') or not v['lic'] or not re.search(r'CC BY|CC-BY|CC0|Public domain|CC BY-SA', v['lic']): continue
    o = W / 'img' / f'{k}.jpg'
    if o.exists(): n += 1; continue
    b = fetch(v['thumb'] or v['url'], 10)
    if b: o.write_bytes(b); n += 1
    if n % 50 == 0: print(n, 'images', flush=True)
print('done', n, flush=True)
