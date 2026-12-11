import assert from 'node:assert/strict';
import { readFile, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createServer } from 'node:http';
import { build } from '../../artifacts/node_modules/esbuild/lib/main.js';
import { Browser, wait, pause } from '../test_diagnosis_workspace/cdp.mjs';

const [privatePath, evidence] = process.argv.slice(2), fixture=JSON.parse(await readFile(privatePath,'utf8'));
const {base,token}=fixture, browser=await new Browser().start(), checks=[];
// An MCP host reads the inline UI resource and serves it in its own iframe.
// The standalone HTTP reader's script-src policy intentionally disallows inline scripts.
const resource=await (await fetch(base+'/artifacts/apps.html')).text();
const host=createServer(async(request,response)=>{
  if(request.url==='/tool') {
    const chunks=[];for await(const chunk of request)chunks.push(chunk);
    const result=await fetch(base+'/data-access/call',{method:'POST',headers:{'Content-Type':'application/json',Authorization:'Bearer '+token},body:Buffer.concat(chunks)});
    response.writeHead(result.status,{'Content-Type':'application/json'});response.end(await result.text());
  } else { response.setHeader('Content-Type','text/html'); response.end(request.url==='/artifacts/apps.html'?resource:'<!doctype html><html><body></body></html>'); }
});
await new Promise(resolve=>host.listen(0,'127.0.0.1',resolve));
const hostBase='http://127.0.0.1:'+host.address().port;
const errors=[];
browser.onEvent=(name,event)=>{if(name==='Runtime.exceptionThrown') errors.push(event.exceptionDetails.exception?.description||event.exceptionDetails.text)};
const root=`document.querySelector('iframe').contentDocument`;
const child=expression=>browser.evaluate(`document.querySelector('iframe').contentWindow.eval(${JSON.stringify(expression)})`);
const view=expression=>child(`(()=>{const v=document.querySelector('[data-block-id=bar]').artifactView,c=v.chart;return ${expression}})()`);
const check=text=>{ checks.push(text); console.log('PASS',text); };
const bundle=await build({stdin:{contents:`
  import {AppBridge,PostMessageTransport} from '@modelcontextprotocol/ext-apps/app-bridge';
  window.connectReport = async function(config) {
    const iframe=document.querySelector('iframe');
    const call=async(name,args)=>{
      const response=await fetch('/tool',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({name,arguments:args})});
      const body=await response.json();return {structuredContent:body,content:[],isError:!response.ok};
    };
    const bridge=window.reportBridge=new AppBridge(null,{name:'FlowSQL browser fixture',version:'1.0.0'},
      {serverTools:{},message:{text:{}},updateModelContext:{text:{}}},{hostContext:{theme:'dark',displayMode:'inline'}});
    window.bridgeMethods=[]; window.addEventListener('message',event=>{if(event.source===iframe.contentWindow)window.bridgeMethods.push(event.data.method||'response')});
    bridge.onerror=error=>{window.bridgeFailure=String(error)};
    bridge.oncalltool=({name,arguments:args})=>call(name,args);
    bridge.onupdatemodelcontext=async context=>{window.modelContext=context;return{}};
    bridge.onmessage=async message=>{window.followMessage=message;return{}};
    bridge.oninitialized=async()=>{
      await bridge.sendToolInput({arguments:{report_id:config.reportId,revision:1}});
      await bridge.sendToolResult(await call('get_report',{report_id:config.reportId,revision:1}));
    };
    await bridge.connect(new PostMessageTransport(iframe.contentWindow,iframe.contentWindow));
    iframe.src='/artifacts/apps.html';
  };
`,resolveDir:fileURLToPath(new URL('../../artifacts/',import.meta.url)),sourcefile:'flowsql-apps-host.js'},bundle:true,platform:'browser',format:'iife',write:false});
try {
  await browser.navigate(hostBase);
  await wait(()=>browser.evaluate('!!document.body'),'host origin');
  await browser.evaluate(`document.body.innerHTML='<iframe title="MCP report" style="border:0;width:100vw;height:100vh;display:block"></iframe>';document.head.querySelectorAll('link,style').forEach(e=>e.remove());document.body.style.margin='0'`);
  await browser.evaluate(bundle.outputFiles[0].text);
  await browser.evaluate(`window.connectReport(${JSON.stringify({reportId:fixture.reports[0].id})})`);
  await wait(()=>child(`document.querySelector('[role=status]')?.textContent.startsWith('报告已加载')`),'actual MCP Apps initialized/report');
  assert.equal(await child('document.documentElement.dataset.theme'),'dark');
  const original=await view('JSON.stringify(c.getOption().series[0].data)');
  for(const [width,height] of [[1366,768],[1920,1080],[768,1024]]) for(const theme of ['light','dark']) {
    await browser.send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false});
    await browser.evaluate(`window.reportBridge.setHostContext({theme:${JSON.stringify(theme)}})`);
    await wait(()=>view(`c.getOption().textStyle.color===${JSON.stringify(theme==='dark'?'#e6edf3':'#1f2328')}`),'host live theme');
    await pause(100);
    assert(await child('document.documentElement.scrollWidth<=innerWidth'));
    assert.equal(await view('JSON.stringify(c.getOption().series[0].data)'),original);
    await browser.screenshot(path.join(evidence,`apps-${width}-${theme}.png`));
  }
  check('official AppBridge handshake, initial host theme and live changes across three windows preserve charts');
  assert(await child(`document.querySelector('#selection-actions').hidden`));
  await browser.click('[data-block-id=table] button[data-row-index="0"]',root);
  await wait(()=>browser.evaluate('!!window.modelContext'),'MCP selected context');
  await wait(()=>child(`!document.querySelector('#continue').disabled`),'MCP follow enabled');
  const selected=await child(`JSON.parse(document.querySelector('#selection').textContent)`);
  assert.deepEqual(selected.rows,[0]);
  await browser.evaluate(`window.reportBridge.setHostContext({theme:'light'})`);
  await wait(()=>child(`document.documentElement.dataset.theme==='light'`),'selected theme');
  assert.equal(await child(`document.querySelector('#selection').dataset.selectionId`),selected.selection_id);
  const height=await child(`document.querySelector('main').getBoundingClientRect().height`);
  await browser.click('#selection-entry .ui-help-trigger',root);
  await wait(()=>child(`!!document.querySelector('dialog[open]')`),'Apps selection details');
  assert.deepEqual(await child(`JSON.parse(document.querySelector('dialog[open] pre').textContent)`),selected);
  await browser.click('dialog[open] [aria-label^="关闭"]',root);
  assert.equal(await child(`document.querySelector('main').getBoundingClientRect().height`),height);
  assert(await child(`document.activeElement.matches('#selection-entry .ui-help-trigger')`));
  await browser.click('#continue',root);
  await wait(()=>browser.evaluate('!!window.followMessage'),'MCP follow request');
  const context=await browser.evaluate('window.modelContext'), message=await browser.evaluate('window.followMessage');
  assert.match(context.content[0].text,new RegExp(selected.selection_id));
  assert.match(message.content[0].text,new RegExp(selected.selection_id));
  check('real table selection, model context and follow message survive theme changes and auxiliary reading');
  assert.deepEqual(browser.errors,[]);
  await writeFile(path.join(evidence,'apps.json'),JSON.stringify({status:'passed',checks,selected:checks.length,executed:checks.length,passed:checks.length,failed:0,skipped:0,host:'official local SDK AppBridge; real artifact HTTP transport'},null,2));
} catch(error) {
  await browser.screenshot(path.join(evidence,'apps-failed.png'));
  await writeFile(path.join(evidence,'apps-failed-dom.txt'),JSON.stringify({state:await browser.evaluate(`(()=>{try{return {body:document.querySelector('iframe')?.contentDocument?.body?.innerText,methods:window.bridgeMethods,error:window.bridgeFailure}}catch(e){return {error:String(e),methods:window.bridgeMethods,bridge:window.bridgeFailure}}})()`),errors},null,2));
  throw error;
} finally { browser.close(); await new Promise(resolve=>host.close(resolve)); }
