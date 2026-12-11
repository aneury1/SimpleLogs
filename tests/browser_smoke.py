#!/usr/bin/env python3
"""UI smoke test against an isolated mock API (requires Python Playwright)."""
from pathlib import Path
import json, sys, time
from playwright.sync_api import sync_playwright

html = Path(__file__).resolve().parents[1].joinpath('src/ui.hpp').read_text().split('R"SLHTML(', 1)[1].split(')SLHTML"', 1)[0].encode()
now = int(time.time() * 1_000_000)
rows = [dict(id=i, timestamp_us=now+i*100000, app=app, unit=app+'.service', pid='2341', host='demo-host', priority=level, payload=msg) for i,(app,level,msg) in enumerate([
 ('elevator',6,'Controller started; firmware 3.2.1'),('motor',6,'Motor ready: velocity=0.0 m/s'),('elevator',4,'Door sensor timeout: retry 1'),('network',6,'Connection established to gateway'),('motor',3,'ERROR: motor communication timeout'),('elevator',6,'Door closed; state=IDLE'),('network',7,'RX frame 0x7e 0x04 0x00'),('elevator',6,'Floor position updated: 4'),('motor',6,'Target speed set to 1.0 m/s'),('network',4,'Heartbeat delay 150 ms'),('elevator',6,'Safety chain verified'),('motor',3,'ERROR: <script>alert(1)</script>'),('network',6,'Connection healthy'),('elevator',6,'Dispatch request floor=7'),('motor',7,'Current=4.2A; torque=12.5Nm')],1)]
with sync_playwright() as p:
 browser=p.chromium.launch(executable_path='/usr/bin/chromium',args=['--no-sandbox']);page=browser.new_page(viewport={'width':1500,'height':930},accept_downloads=True)
 errors=[];page.on('pageerror',lambda e: errors.append(str(e)));page.set_content(html.decode().replace('<script>', '<script>window.mockRows='+json.dumps(rows).replace('</','<\\/')+';window.fetch=async (url)=>{let a=Number(url.split("/")[3]);let r=window.mockRows;return {ok:true,text:async()=>JSON.stringify({entries:r.filter(x=>x.id>a),epoch:"demo",first:1,last:r.length,retained:r.length,dropped:0,state:"following",detail:"",gap:false,reset:false,next:r.length,more:false})}};</script><script>',1));page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 15')")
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
 page.locator('#pause').click();page.evaluate('(row)=>window.mockRows.push(row)',dict(rows[0],id=16,payload='Live appended message'));page.wait_for_function("document.querySelector('#counts').textContent.includes('browser 16')");assert page.locator('.log').filter(has_text='Live appended message').count()==0
 page.locator('#pause').click();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 16')");assert page.locator('.log').filter(has_text='Live appended message').count()==1
 page.locator('#negativePayload').fill('heartbeat\nhealthcheck');page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 15 /')")
 page.evaluate('(rows)=>window.mockRows.push(...rows)',[dict(rows[0],id=17,payload='HEARTBEAT live message'),dict(rows[0],id=18,payload='New error live message')]);page.wait_for_function("document.querySelector('#counts').textContent.includes('browser 18')")
 assert 'Visible 16 /' in page.locator('#counts').inner_text()
 assert page.locator('.log').filter(has_text='HEARTBEAT live message').count()==0
 assert page.locator('.log').filter(has_text='New error live message').count()==1
 page.locator('#negativeEnabled').uncheck();page.wait_for_function("document.querySelector('#counts').textContent.includes('Visible 18 /')")
 assert page.locator('.log').filter(has_text='HEARTBEAT live message').count()==1
 page.locator('#reset').click()
 if len(sys.argv)>1:
  page.locator('.log').filter(has_text='motor communication timeout').click();page.locator('aside').evaluate('(e)=>e.scrollTop=0');page.screenshot(path=sys.argv[1])
 assert not errors,errors;browser.close();print('Browser smoke: positive/negative filters, regex, row colors, safe text, filtered exports, pause/resume and live exclusions passed')
