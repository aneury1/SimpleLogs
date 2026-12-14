#!/usr/bin/env python3
"""UI smoke test against a real local WebSocket mock (requires Playwright and aiohttp)."""
from pathlib import Path
import json, sys, time, asyncio, threading, base64
from aiohttp import web
from playwright.sync_api import sync_playwright

html = Path(__file__).resolve().parents[1].joinpath('src/ui.hpp').read_text().split('R"SLHTML(', 1)[1].split(')SLHTML"', 1)[0].encode()
now = int(time.time() * 1_000_000)
rows = [dict(id=i, timestamp_us=now+i*100000, app=app, unit=app+'.service', pid='2341', host='demo-host', priority=level, payload=msg) for i,(app,level,msg) in enumerate([
 ('elevator',6,'Controller started; firmware 3.2.1'),('motor',6,'Motor ready: velocity=0.0 m/s'),('elevator',4,'Door sensor timeout: retry 1'),('network',6,'Connection established to gateway'),('motor',3,'ERROR: motor communication timeout'),('elevator',6,'Door closed; state=IDLE'),('network',7,'RX frame 0x7e 0x04 0x00'),('elevator',6,'Floor position updated: 4'),('motor',6,'Target speed set to 1.0 m/s'),('network',4,'Heartbeat delay 150 ms'),('elevator',6,'Safety chain verified'),('motor',3,'ERROR: <script>alert(1)</script>'),('network',6,'Connection healthy'),('elevator',6,'Dispatch request floor=7'),('motor',7,'Current=4.2A; torque=12.5Nm')],1)]
# Real TCP/WebSocket transport; the C++ hub itself is tested in live_tests.cpp.
loop=asyncio.new_event_loop();ready=threading.Event();clients={};port=None;runner=None
async def index(request):return web.Response(body=html,content_type='text/html',headers={'Content-Security-Policy':"default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:"})
async def token(request):return web.json_response({'token':'demo-token'})
async def pump(ws):
 c=clients.get(ws)
 if not c or c['pending']:return
 batch=[r for r in rows if r['id']>c['after']]
 if not batch and not c['first']:return
 c['first']=False;c['after']=batch[-1]['id'] if batch else c['after'];c['pending']=True
 raw=json.dumps(dict(entries=batch,epoch='demo',first=1,last=len(rows),retained=len(rows),dropped=0,state='following',detail='',gap=False,reset=False,next=c['after'],more=False))
 if len(raw)>100000:
  # Test the UI chunk decoder and acknowledgments with a single complete chunk.
  await ws.send_json({'chunk':base64.b64encode(raw.encode()).decode(),'final':True})
 else:await ws.send_str(raw)
async def stream(request):
 ws=web.WebSocketResponse();await ws.prepare(request)
 try:
  async for msg in ws:
   if msg.data.startswith('subscribe demo-token '):
    _,_,after,epoch=msg.data.split();clients[ws]={'after':int(after),'pending':False,'first':True};await pump(ws)
   elif msg.data=='ack' and ws in clients:clients[ws]['pending']=False;await pump(ws)
 finally:clients.pop(ws,None)
 return ws
async def start():
 global port,runner
 app=web.Application();app.router.add_get('/',index);app.router.add_get('/api/stream-token',token);app.router.add_get('/ws/logs',stream);runner=web.AppRunner(app);await runner.setup();site=web.TCPSite(runner,'127.0.0.1',0);await site.start();port=site._server.sockets[0].getsockname()[1];ready.set()
def worker():
 asyncio.set_event_loop(loop);loop.run_until_complete(start());loop.run_forever()
threading.Thread(target=worker,daemon=True).start();assert ready.wait(10)
async def add(records):
 rows.extend(records)
 for ws in list(clients):await pump(ws)
def publish(*records):asyncio.run_coroutine_threadsafe(add(records),loop).result(10)
async def drop():
 for ws in list(clients):await ws.close()
with sync_playwright() as p:
 browser=p.chromium.launch(executable_path='/usr/bin/chromium',args=['--no-sandbox']);page=browser.new_page(viewport={'width':1500,'height':930},accept_downloads=True)
 errors=[];requests=[];page.on('pageerror',lambda e: errors.append(str(e)));page.on('request',lambda r:requests.append(r.url));page.goto(f'http://127.0.0.1:{port}/');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 15')")
 page.locator('#app').fill('motor');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 5')")
 page.locator('#app').fill('');page.locator('#mode').select_option('regex');page.locator('#payload').fill('ERROR|timeout');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 3')")
 # Independent negative filtering combines with the existing positive filter.
 page.locator('#negativePayload').fill('retry\n<script>');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 1 /')")
 assert page.locator('.log').filter(has_text='motor communication timeout').count()==1
 assert page.locator('.log').filter(has_text='Door sensor timeout').count()==0
 with page.expect_download() as excluded_dl: page.locator('#exportJson').click()
 exported=json.loads(Path(excluded_dl.value.path()).read_text());assert len(exported)==1 and exported[0]['id']==5
 page.locator('#negativeEnabled').uncheck();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 3 /')")
 assert page.locator('#negativePayload').input_value()=='retry\n<script>'
 page.locator('#negativeEnabled').check();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 1 /')")
 page.locator('#negativeMode').select_option('regex');page.locator('#negativePayload').fill('retry [0-9]+\n<.*>');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 1 /')")
 page.locator('#negativePayload').fill('retry [0-9]+\n[');assert 'line 2' in page.locator('#negativeError').inner_text();assert 'Visible 1 /' in page.locator('#counts').inner_text()
 page.locator('#clearNegative').click();assert page.locator('#payload').input_value()=='ERROR|timeout';assert page.locator('#negativeError').inner_text()==''
 page.locator('#reset').click();page.locator('#negativeField').select_option('app');page.locator('#negativeMode').select_option('exact');page.locator('#negativePayload').fill('MOTOR\nnetwork');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 6 /')")
 page.locator('#negativeCase').check();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 11 /')")
 page.locator('#reset').click();assert page.locator('#negativePayload').input_value()=='' and page.locator('#negativeEnabled').is_checked()
 assert page.locator('#negativeField').input_value()=='payload' and page.locator('#negativeMode').input_value()=='contains'
 page.locator('#mode').select_option('regex');page.locator('#payload').fill('ERROR|timeout')
 page.locator('#payload').fill('[');assert 'Invalid regex' in page.locator('#filterError').inner_text();page.locator('#reset').click()
 page.locator('#rulePattern').fill('timeout');page.locator('#ruleColor').fill('#724b1d');page.locator('#addRule').click();assert page.locator('.log').filter(has_text='Door sensor timeout').evaluate('(e)=>e.style.backgroundColor')=='rgb(114, 75, 29)'
 page.locator('.log').filter(has_text='ERROR: <script>').click();assert '<script>alert(1)</script>' in page.locator('#details').inner_text()
 with page.expect_download() as dl: page.locator('#exportCsv').click()
 assert dl.value.suggested_filename.endswith('.csv')
 page.locator('#pause').click();publish(dict(rows[0],id=16,payload='Live appended message'));page.wait_for_function("document.querySelector('#counts').textContent.includes('browser 16')");assert page.locator('.log').filter(has_text='Live appended message').count()==0
 page.locator('#pause').click();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 16')");assert page.locator('.log').filter(has_text='Live appended message').count()==1
 page.locator('#negativePayload').fill('heartbeat\nhealthcheck');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 15 /')")
 publish(dict(rows[0],id=17,payload='HEARTBEAT live message'),dict(rows[0],id=18,payload='New error live message'));page.wait_for_function("document.querySelector('#counts').textContent.includes('browser 18')")
 assert 'Visible 16 /' in page.locator('#counts').inner_text()
 assert page.locator('.log').filter(has_text='HEARTBEAT live message').count()==0
 assert page.locator('.log').filter(has_text='New error live message').count()==1
 page.locator('#negativeEnabled').uncheck();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 18 /')")
 assert page.locator('.log').filter(has_text='HEARTBEAT live message').count()==1
 page.locator('#reset').click()
 if len(sys.argv)>1:
  page.locator('.log').filter(has_text='motor communication timeout').click();page.locator('aside').evaluate('(e)=>e.scrollTop=0');page.screenshot(path=sys.argv[1])
 asyncio.run_coroutine_threadsafe(drop(),loop).result(10)
 publish(dict(rows[0],id=19,payload='While disconnected'))
 page.wait_for_function("document.querySelector('#counts').textContent.includes('browser 19')")
 publish(dict(rows[0],id=20,payload='x'*120000+' CHUNK END'))
 page.wait_for_function("document.querySelector('#counts').textContent.includes('browser 20')")
 assert not any('/api/logs' in u for u in requests),requests
 assert not errors,errors;browser.close();print('Browser smoke: real WebSocket, reconnect catch-up, chunk decoder, filters, colors, exports, pause/resume passed')
asyncio.run_coroutine_threadsafe(runner.cleanup(),loop).result(10);loop.call_soon_threadsafe(loop.stop)
