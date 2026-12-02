import { spawn } from 'node:child_process';
import { mkdtemp, readdir, writeFile } from 'node:fs/promises';
import { homedir, tmpdir } from 'node:os';
import path from 'node:path';
export const pause = (ms) => new Promise((r) => setTimeout(r, ms));
export async function wait(fn, label, milliseconds = 20000) {
  const deadline = Date.now() + milliseconds;
  while (Date.now() < deadline) { try { if (await fn()) return; } catch {} await pause(100); }
  throw Error('等待超时：' + label);
}
export class Browser {
  async start() {
    const cache = path.join(homedir(), '.cache/ms-playwright');
    const installed = (await readdir(cache)).filter((p) => p.startsWith('chromium_headless_shell-')).sort().at(-1);
    const executable = process.env.FLOWSQL_TEST_CHROMIUM || path.join(cache, installed, 'chrome-headless-shell-linux64/chrome-headless-shell');
    this.process = spawn(executable, ['--no-sandbox', '--disable-gpu', '--disable-dev-shm-usage', '--remote-debugging-port=0', '--user-data-dir=' + await mkdtemp(path.join(tmpdir(), 'flowsql-workspace-browser-')), 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
    let logs = ''; this.process.stderr.on('data', (d) => { logs += d; });
    await wait(() => logs.includes('DevTools listening on'), 'Chromium启动');
    const endpoint = logs.match(/DevTools listening on (ws:\/\/\S+)/)[1];
    const pages = await (await fetch(endpoint.replace('ws://', 'http://').split('/devtools/')[0] + '/json/list')).json();
    this.socket = new WebSocket(pages.find((p) => p.type === 'page').webSocketDebuggerUrl);
    await new Promise((resolve, reject) => { this.socket.onopen = resolve; this.socket.onerror = reject; });
    this.pending = new Map(); this.next = 0; this.errors = [];
    this.socket.onmessage = (event) => {
      const message = JSON.parse(event.data), call = this.pending.get(message.id);
      if(message.method) this.onEvent?.(message.method,message.params);
      if (message.method === 'Runtime.exceptionThrown') this.errors.push(message.params.exceptionDetails.text);
      if (call) { this.pending.delete(message.id); message.error ? call.reject(Error(message.error.message)) : call.resolve(message.result); }
    };
    await this.send('Runtime.enable'); await this.send('Page.enable');
    await this.send('Emulation.setDeviceMetricsOverride', { width: 1440, height: 1000, deviceScaleFactor: 1, mobile: false });
    return this;
  }
  send(method, params = {}) {
    const id = ++this.next;
    return new Promise((resolve, reject) => { this.pending.set(id, { resolve, reject }); this.socket.send(JSON.stringify({ id, method, params })); });
  }
  async evaluate(expression) {
    const result = await this.send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true });
    if (result.exceptionDetails) throw Error('浏览器执行失败：' + result.exceptionDetails.text);
    return result.result.value;
  }
  async navigate(url) { await this.send('Page.navigate', { url }); await pause(200); }
  async click(selector, root = 'document') {
    const point = await this.evaluate(`(()=>{const d=${root},e=d.querySelector(${JSON.stringify(selector)});if(!e)throw Error('missing control');e.scrollIntoView({block:'center'});let r=e.getBoundingClientRect(),x=r.x+r.width/2,y=r.y+r.height/2,w=(d.ownerDocument||d).defaultView;while(w.frameElement){const f=w.frameElement.getBoundingClientRect();x+=f.x;y+=f.y;w=w.parent;}return{x,y}})()`);
    this.lastClick = { selector, point, hit: await this.evaluate(`(()=>{const e=document.elementFromPoint(${point.x},${point.y});return {tag:e?.tagName,title:e?.title,id:e?.id}})()`) };
    await this.send('Input.dispatchMouseEvent', { type: 'mouseMoved', ...point });
    await this.send('Input.dispatchMouseEvent', { type: 'mousePressed', button: 'left', clickCount: 1, ...point });
    await this.send('Input.dispatchMouseEvent', { type: 'mouseReleased', button: 'left', clickCount: 1, ...point });
  }
  async key(key, modifiers = 0) {
    const codes = {Home:36,End:35,ArrowDown:40,ArrowUp:38,Enter:13,Tab:9};
    const windowsVirtualKeyCode = codes[key] || (key.length===1 ? key.toUpperCase().charCodeAt(0) : 0);
    const code = key.length===1 && /[a-z]/i.test(key) ? 'Key'+key.toUpperCase() : key;
    await this.send('Input.dispatchKeyEvent', { type: 'keyDown', key, code, modifiers, windowsVirtualKeyCode });
    await this.send('Input.dispatchKeyEvent', { type: 'keyUp', key, code, modifiers, windowsVirtualKeyCode });
  }
  async fill(selector, value, root) {
    await this.click(selector, root); await this.key('a', 2);
    await this.send('Input.insertText', { text: value }); await this.key('Tab');
  }
  async select(selector, index, root) {
    await this.click(selector, root); await this.key('Home');
    for (let i = 0; i < index; ++i) await this.key('ArrowDown');
    await this.key('Enter'); await this.key('Tab');
  }
  async screenshot(file) {
    const result = await this.send('Page.captureScreenshot', { format: 'png' });
    await writeFile(file, Buffer.from(result.data, 'base64'));
  }
  close() { this.socket?.close(); this.process?.kill('SIGTERM'); }
}
