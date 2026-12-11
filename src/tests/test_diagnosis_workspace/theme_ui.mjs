import { readFile, writeFile } from 'node:fs/promises';
import assert from 'node:assert/strict';
import path from 'node:path';
import { Browser, wait, pause } from './cdp.mjs';
const [privateFile, evidence] = process.argv.slice(2);
const settings = JSON.parse(await readFile(privateFile, 'utf8'));
const browser = await new Browser().start();
const exceptions = [];
browser.onEvent = (name, payload) => { if (name === 'Runtime.exceptionThrown') exceptions.push(payload.exceptionDetails); };
const child = 'document.querySelector(".diagnosis-host iframe").contentDocument';
const matrix = async (mode, root = 'document') => {
  for (const [width,height] of [[1366,768],[1920,1080],[768,1024]]) for (const theme of ['light','dark']) {
    await browser.send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false});
    if (await browser.evaluate(`(${root}).documentElement.classList.contains('dark')!==${theme==='dark'}`))
      await browser.click(mode==='embedded'?'[title="切换主题"]':'#theme');
    await wait(()=>browser.evaluate(`(${root}).documentElement.classList.contains('dark')===${theme==='dark'}`),'matrix theme');
    assert(await browser.evaluate(`(${root}).documentElement.scrollWidth<=(${root}).defaultView.innerWidth`),`${mode} ${width} overflow`);
    const before=await browser.evaluate(`(${root}).querySelector('.conversation-scroll').getBoundingClientRect().height`);
    await browser.screenshot(path.join(evidence,`${mode}-${width}-${theme}.png`));
    await browser.click('#settings',root);
    await wait(()=>browser.evaluate(`(${root}).querySelector('#connect-dialog').open`),'connection details');
    assert.equal(await browser.evaluate(`(${root}).querySelector('.conversation-scroll').getBoundingClientRect().height`),before);
    await browser.screenshot(path.join(evidence,`${mode}-${width}-${theme}-dialog.png`));
    await browser.click('#close-connect',root);
  }
  await browser.send('Emulation.setDeviceMetricsOverride',{width:1366,height:768,deviceScaleFactor:1,mobile:false});
};
try {
  await browser.navigate(settings.direct + '/diagnosis/?embed=1');
  await wait(() => browser.evaluate('document.querySelector("#settings")?.disabled===false'), '独立入口');
  assert.equal(await browser.evaluate('getComputedStyle(document.querySelector(".brand")).display!=="none"'), true);
  await browser.click('#theme');
  assert.equal(await browser.evaluate('document.documentElement.classList.contains("dark")'), true);
  await browser.navigate(settings.direct + '/diagnosis/');
  await wait(() => browser.evaluate('document.documentElement.classList.contains("dark")'), '独立深色恢复');
  await browser.screenshot(path.join(evidence, 'standalone-dark.png'));
  await matrix('standalone');
  await browser.navigate(settings.host + '/diagnose');
  await wait(() => browser.evaluate(`${child}.body.dataset.embedded==='true'`), '真实主站嵌入');
  const background = `getComputedStyle(${child}.body).backgroundColor`;
  assert.equal(await browser.evaluate(background), 'rgb(246, 248, 250)');
  assert.equal(await browser.evaluate(`getComputedStyle(${child}.querySelector('.brand')).display`), 'none');
  assert.equal(await browser.evaluate(`${child}.querySelector('#theme').hidden`), true);
  await browser.click('[title="切换主题"]');
  await wait(() => browser.evaluate(`${child}.documentElement.classList.contains('dark')`), '主站实时切换深色');
  assert.equal(await browser.evaluate(background), 'rgb(13, 17, 23)');
  assert.equal(await browser.evaluate(`${child}.defaultView.localStorage.getItem('diagnosis-theme')`), null);
  await wait(() => browser.evaluate('getComputedStyle(document.querySelector(".app-nav")).backgroundColor==="rgb(22, 27, 34)"'), '主站主题过渡完成');
  await browser.screenshot(path.join(evidence, 'host-dark.png'));
  await browser.evaluate(`(()=>{const sibling=document.createElement('iframe');sibling.hidden=true;sibling.srcdoc="<script>parent.document.querySelector('.diagnosis-host iframe').contentWindow.postMessage({type:'diagnosis-theme',payload:{theme:'light'}},parent.location.origin);parent.themeProbeSent=true<\/script>";document.body.append(sibling);})()`);
  await wait(() => browser.evaluate('window.themeProbeSent===true'), '其他窗口已发送主题消息');
  await pause(100);
  assert.equal(await browser.evaluate(`${child}.documentElement.classList.contains('dark')`), true);
  await browser.evaluate(`${child}.defaultView.dispatchEvent(new MessageEvent('message',{data:{type:'diagnosis-theme',payload:{theme:'light'}},origin:'https://untrusted.invalid',source:window}))`);
  assert.equal(await browser.evaluate(`${child}.documentElement.classList.contains('dark')`), true);
  await browser.navigate(settings.host + '/diagnose');
  await wait(() => browser.evaluate(`${child}.documentElement.classList.contains('dark')`), '主站刷新同步主题');
  await browser.click('[title="切换主题"]');
  await wait(() => browser.evaluate(`!${child}.documentElement.classList.contains('dark')`), '主站切换浅色');
  await wait(() => browser.evaluate('getComputedStyle(document.querySelector(".app-nav")).backgroundColor==="rgb(255, 255, 255)"'), '主站浅色过渡完成');
  await browser.screenshot(path.join(evidence, 'host-light.png'));
  await matrix('embedded',child);
  await browser.navigate(settings.direct + '/diagnosis/');
  await wait(() => browser.evaluate('document.documentElement.classList.contains("dark")'), '宿主不覆盖独立偏好');
  assert.deepEqual(browser.errors, []);
  await writeFile(path.join(evidence, 'checks.json'), JSON.stringify({status:'passed',checks:['host_light_dark','host_refresh','single_brand','standalone_persistence','no_host_preference_overwrite','wrong_window_rejected','wrong_origin_rejected']},null,2));
} catch (error) {
  await browser.screenshot(path.join(evidence, 'failure.png'));
  await writeFile(path.join(evidence, 'exceptions.json'), JSON.stringify(exceptions, null, 2));
  throw error;
} finally { browser.close(); }
