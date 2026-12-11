#!/usr/bin/env python3
"""Run against the actual SimpleLogs executable on a host with a readable journal.
Usage: python3 tests/http_smoke.py http://127.0.0.1:9090
Optional environment variables: SIMPLELOGS_USER / SIMPLELOGS_PASSWORD.
"""
import base64, json, os, sys, time, urllib.request, subprocess, uuid
base = sys.argv[1].rstrip('/') if len(sys.argv)>1 else 'http://127.0.0.1:9090'
def get(path):
    req=urllib.request.Request(base+path)
    if os.getenv('SIMPLELOGS_PASSWORD'):
        raw=os.getenv('SIMPLELOGS_USER','logs')+':'+os.environ['SIMPLELOGS_PASSWORD']
        req.add_header('Authorization','Basic '+base64.b64encode(raw.encode()).decode())
    with urllib.request.urlopen(req,timeout=30) as r:
        return json.load(r)
p=get('/api/logs/0/1/initial'); assert isinstance(p['entries'],list), p
q=get('/api/logs?after=0&limit=1&epoch='); assert q['epoch']==p['epoch'], q
q=get('/api/logs?after=0;limit=1;epoch='); assert q['epoch']==p['epoch'], q
# A missing value must not crash the legacy parser.
assert 'entries' in get('/api/logs?ignored')
marker='simplelogs-regression-'+uuid.uuid4().hex
last=p['last']; epoch=p['epoch']
subprocess.run(['logger','-t','simplelogs-test',marker],check=True)
deadline=time.monotonic()+30
while time.monotonic()<deadline:
    p=get(f'/api/logs/{last}/1000/{epoch}')
    assert not p['reset'],p
    if any(marker in e['payload'] for e in p['entries']):
        print('PASS: HTTP query parsing, pagination and real journal live capture');break
    last=p['next']; time.sleep(0.25)
else:
    raise SystemExit('FAIL: test message not received; collector: '+p.get('state','')+' '+p.get('detail',''))
