#!/usr/bin/env python3
"""Live integration test against SimpleLogs + journald; pip install websockets."""
import asyncio, base64, json, os, subprocess, sys, time, urllib.request, uuid
import websockets
base=sys.argv[1].rstrip('/') if len(sys.argv)>1 else 'http://127.0.0.1:9090'
uri=base.replace('https://','wss://',1).replace('http://','ws://',1)+'/ws/logs'
def get(path):
    req=urllib.request.Request(base+path)
    if os.getenv('SIMPLELOGS_PASSWORD'):
        raw=os.getenv('SIMPLELOGS_USER','logs')+':'+os.environ['SIMPLELOGS_PASSWORD']
        req.add_header('Authorization','Basic '+base64.b64encode(raw.encode()).decode())
    with urllib.request.urlopen(req,timeout=10) as res:return json.load(res)
async def page(ws):
    parts=[]
    while True:
        p=json.loads(await ws.recv())
        if 'error' in p:raise RuntimeError(p['error'])
        if 'chunk' in p:
            parts.append(base64.b64decode(p['chunk']));await ws.send('ack')
            if p['final']:return json.loads(b''.join(parts))
        else:
            await ws.send('ack');return p
async def find(ws,marker):
    while True:
        p=await page(ws)
        if any(marker in e['payload'] for e in p['entries']):return p
async def main():
    token=get('/api/stream-token')['token'];head=get('/api/logs?after=0&limit=1');epoch=head['epoch'];last=head['last']
    async with websockets.connect(uri) as ws:
        await ws.send('subscribe invalid 0 initial');assert 'error' in json.loads(await ws.recv())
    async with websockets.connect(uri) as a,websockets.connect(uri) as b:
        for ws in (a,b):await ws.send(f'subscribe {token} {last} {epoch}');await asyncio.wait_for(page(ws),10)
        marker='simplelogs-live-'+uuid.uuid4().hex;started=time.monotonic();subprocess.run(['logger','-t','simplelogs-test',marker],check=True)
        pa,pb=await asyncio.wait_for(asyncio.gather(find(a,marker),find(b,marker)),15)
        print(f'PASS: both clients received journal marker in {(time.monotonic()-started)*1000:.1f} ms');last=pa['next'];epoch=pa['epoch']
    marker='simplelogs-reconnect-'+uuid.uuid4().hex;subprocess.run(['logger','-t','simplelogs-test',marker],check=True)
    async with websockets.connect(uri) as a:
        await a.send(f'subscribe {token} {last} {epoch}');await asyncio.wait_for(find(a,marker),15)
    print('PASS: reconnect resumed from the last acknowledged page')
asyncio.run(main())
