import {readFile} from 'node:fs/promises';
import path from 'node:path';
import assert from 'node:assert/strict';
import {Browser,wait} from './cdp.mjs';
const [privateFile,evidence]=process.argv.slice(2),settings=JSON.parse(await readFile(privateFile,'utf8'));
const browser=await new Browser().start();
try{
  await browser.navigate(settings.direct+'/diagnosis/');await wait(()=>browser.evaluate('document.querySelector("#settings")?.disabled===false'),'仓库外静态包');
  await browser.click('#settings');await wait(()=>browser.evaluate('document.querySelector("#connect-dialog").open'),'独立包连接界面');
  await browser.navigate(settings.host+'/');await wait(()=>browser.evaluate('document.querySelector("#status").textContent.includes("已验证来源")'),'受信任跨来源握手');
  await browser.screenshot(path.join(evidence,'cross-origin.png'));assert.deepEqual(browser.errors,[]);
}finally{browser.close();}
