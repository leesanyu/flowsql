import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { openBrowser } from "../test_visualization/browser_support.mjs";

const [privatePath, evidence] = process.argv.slice(2);
const fixture = JSON.parse(await readFile(privatePath, "utf8"));
const { base, token } = fixture;
const browser = await openBrowser(base);
const { send, evaluate, wait, pause } = browser;
const checks = [],
  calls = [];
const check = (name) => {
  checks.push(name);
  console.log("PASS", name);
};
const value = (text) => JSON.stringify(text);
async function click(selector) {
  const p = await evaluate(
    `(()=>{const e=document.querySelector(${value(selector)});if(!e)throw Error('missing click target');e.scrollIntoView({block:'nearest'});const b=e.getBoundingClientRect();return {x:b.x+b.width/2,y:b.y+b.height/2}})()`,
  );
  await send("Input.dispatchMouseEvent", { type: "mouseMoved", ...p });
  await send("Input.dispatchMouseEvent", {
    type: "mousePressed",
    ...p,
    button: "left",
    clickCount: 1,
  });
  await send("Input.dispatchMouseEvent", {
    type: "mouseReleased",
    ...p,
    button: "left",
    clickCount: 1,
  });
}
async function clickPoint(p) {
  await send("Input.dispatchMouseEvent", {
    type: "mouseMoved",
    x: p[0],
    y: p[1],
  });
  await send("Input.dispatchMouseEvent", {
    type: "mousePressed",
    x: p[0],
    y: p[1],
    button: "left",
    clickCount: 1,
  });
  await send("Input.dispatchMouseEvent", {
    type: "mouseReleased",
    x: p[0],
    y: p[1],
    button: "left",
    clickCount: 1,
  });
}
async function focus(id) {
  await evaluate(
    `document.querySelector('section[data-block-id="${id}"]').scrollIntoView({block:'start'})`,
  );
  await pause(80);
}
const view = (id, expression) =>
  `(()=>{const section=document.querySelector('section[data-block-id="${id}"]'),v=section.artifactView,c=v.chart;return (${expression})})()`;
async function selected(before) {
  await wait(
    () =>
      evaluate(
        `document.querySelector('#selection').dataset.selectionId && document.querySelector('#selection').dataset.selectionId!==${value(before)}`,
      ),
    "saved selection",
  );
  return JSON.parse(
    await evaluate("document.querySelector('#selection').textContent"),
  );
}
async function load(report) {
  await send("Page.navigate", {
    url:
      base +
      "/artifacts/?report_id=" +
      encodeURIComponent(report.id) +
      "&revision=1",
  });
  await wait(
    () =>
      evaluate(
        `location.search.includes(${value(report.id)}) && !!document.querySelector('form') && typeof document.querySelector('form').onsubmit==='function'`,
      ),
    "reader module",
  );
  await evaluate(
    `document.querySelector('input[name=token]').value=${value(token)}`,
  );
  await click("form button");
  await wait(
    () =>
      evaluate(
        "document.querySelector('[role=status]').textContent.startsWith('报告已加载')",
      ),
    "report load " + report.name,
  );
  assert.deepEqual(
    await evaluate(
      "[...document.querySelectorAll('[role=alert]')].map(e=>e.textContent)",
    ),
    [],
  );
  assert.equal(
    await evaluate("document.querySelector('input[name=token]').value"),
    "",
  );
  assert.equal(
    await evaluate("Object.keys(localStorage).filter(key=>key!=='theme').length + sessionStorage.length"),
    0,
  );
  assert(await evaluate(`!localStorage.getItem('theme') || ['light','dark'].includes(localStorage.getItem('theme'))`));
  assert.equal(
    new URL(await evaluate("location.href")).searchParams.has("token"),
    false,
  );
}
async function screenshot(id, name) {
  await focus(id);
  const clip = await evaluate(
    `(()=>{const b=document.querySelector('section[data-block-id="${id}"] .artifact-chart').getBoundingClientRect();return {x:b.x+scrollX,y:b.y+scrollY,width:b.width,height:b.height,scale:1}})()`,
  );
  const png = await send("Page.captureScreenshot", {
    format: "png",
    captureBeyondViewport: true,
    clip,
  });
  await writeFile(
    path.join(evidence, name + ".png"),
    Buffer.from(png.data, "base64"),
  );
}
try {
  await send("Emulation.setDeviceMetricsOverride", {
    width: 1280,
    height: 900,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await send("Page.addScriptToEvaluateOnNewDocument", {
    source: `window.__artifactCalls=[];const originalFetch=window.fetch;window.fetch=function(...args){const body=args[1]?.body;if(body)window.__artifactCalls.push(JSON.parse(body).name);return originalFetch.apply(this,args)}`,
  });
  for (const report of fixture.reports) {
    await load(report);
    if (report === fixture.reports[0]) {
      const saved = await evaluate(view('bar', 'JSON.stringify(c.getOption().series[0].data)'));
      for (const [width,height] of [[1366,768],[1920,1080],[768,1024]]) for (const theme of ['light','dark']) {
        await send('Emulation.setDeviceMetricsOverride',{width,height,deviceScaleFactor:1,mobile:false});
        if (await evaluate(`document.documentElement.classList.contains('dark')!==${theme==='dark'}`)) await click('#theme');
        await wait(()=>evaluate(view('bar',`c.getOption().textStyle.color==='${theme==='dark'?'#e6edf3':'#1f2328'}'`)),'reader theme');
        await pause(100);
        assert(await evaluate('document.documentElement.scrollWidth<=innerWidth'),`${width} ${theme} report overflow`);
        assert.equal(await evaluate(view('bar','JSON.stringify(c.getOption().series[0].data)')),saved);
        await writeFile(path.join(evidence,`reader-${width}-${theme}.png`),Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'));
      }
      await click('#theme');
      await send('Emulation.setDeviceMetricsOverride',{width:1280,height:900,deviceScaleFactor:1,mobile:false});
      await pause(100);
      check('three windows and both reader themes preserve data without page overflow');
    }
    assert.equal(
      await evaluate("document.querySelectorAll('.artifact-chart svg').length"),
      8,
    );
    assert.match(
      await evaluate("document.body.textContent"),
      /9007199254740993/,
    );
    assert.match(
      await evaluate("document.body.textContent"),
      /08:00:00\.123456789/,
    );
    assert.match(
      await evaluate(view("line", "v.model.categories[0]")),
      /Asia\/Shanghai/,
    );
    assert.match(
      await evaluate(view("stack", "c.getOption().yAxis[0].name")),
      /calc.ratio/,
    );
    const lineValues = await evaluate(
      view("line", "c.getOption().series[0].data.map(p=>p.labelText)"),
    );
    assert(lineValues[0].includes(report.unit));
    for (const kind of [
      "line",
      "bar",
      "pie",
      "histogram",
      "stack",
      "scatter",
      "box",
      "heatmap",
    ]) {
      const count = await evaluate(
        view(kind, "c.getOption().series.flatMap(s=>s.data).length"),
      );
      assert(count > 0, report.name + ":" + kind);
      if (report === fixture.reports[0])
        await screenshot(kind, report.name + "-" + kind);
    }
    check(
      report.name +
        " same eight chart components, exact table and explicit timezone",
    );
    if (report !== fixture.reports[0]) {
      calls.push(...(await evaluate("window.__artifactCalls")));
      continue;
    }
    const chartBefore = await evaluate(
      view("line", "JSON.stringify(c.getOption().series[0].data)"),
    );
    assert.equal(await evaluate(view("bar", "section.querySelectorAll('[data-action=reset-zoom]').length")), 0);
    assert.equal(await evaluate(view("line", "section.querySelector('[data-action=reset-zoom]').hidden")), true);
    assert(await evaluate(view("bar", "section.textContent.includes('对应完整数据（分页）')")));
    await click('section[data-block-id="bar"] > .ui-details > .ui-help-trigger');
    await wait(() => evaluate("!!document.querySelector('dialog.ui-dialog[open] table')"), "report chart full data");
    assert.equal(await evaluate("document.querySelectorAll('dialog.ui-dialog[open] tbody tr').length"), 6);
    await click('dialog.ui-dialog[open] [aria-label^="关闭"]');
    await evaluate(
      view("line", "c.dispatchAction({type:'dataZoom',start:20,end:80})"),
    );
    assert.equal(await evaluate(view("line", "section.querySelector('[data-action=reset-zoom]').hidden")), false);
    await evaluate("document.documentElement.classList.add('dark')");
    await wait(
      () => evaluate(view("line", "c.getOption().textStyle.color==='#e6edf3'")),
      "dark chart appearance",
    );
    assert.equal(
      await evaluate(view("line", "c.getOption().dataZoom[0].start")),
      20,
    );
    assert.equal(
      await evaluate(
        view("line", "JSON.stringify(c.getOption().series[0].data)"),
      ),
      chartBefore,
    );
    await evaluate("document.documentElement.classList.remove('dark')");
    await wait(
      () => evaluate(view("line", "c.getOption().textStyle.color==='#1f2328'")),
      "light chart appearance",
    );
    await evaluate(
      view("line", "c.dispatchAction({type:'dataZoom',start:0,end:100})"),
    );
    assert.equal(await evaluate(view("line", "section.querySelector('[data-action=reset-zoom]').hidden")), true);
    check("theme changes retain exact chart values and zoom");
    await focus("bar");
    let before = await evaluate(
      "document.querySelector('#selection').dataset.selectionId",
    );
    const barPoint = await evaluate(
      view(
        "bar",
        "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=c.getModel().getSeriesByIndex(0).getData().getItemLayout(4);return [b.x+p.x+p.width/2,b.y+p.y+p.height/2]})()",
      ),
    );
    await clickPoint(barPoint);
    let selection = await selected(before);
    assert.deepEqual(selection.rows, [4]);
    assert.equal(selection.context_revision, report.name + "-context");
    assert.equal(selection.time_window.timezone, "Asia/Shanghai");
    assert.equal(selection.report_revision, 1);
    check("real bar click saves exact report/context/row identity");
    await focus("scatter");
    await click('section[data-block-id="scatter"] button[aria-pressed]');
    const rectangle = await evaluate(
      view(
        "scatter",
        "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=c.convertToPixel({seriesIndex:0},v.model.projections[1].value),q=c.convertToPixel({seriesIndex:0},v.model.projections[3].value);return [b.x+Math.min(p[0],q[0])-5,b.y+Math.min(p[1],q[1])-5,b.x+Math.max(p[0],q[0])+5,b.y+Math.max(p[1],q[1])+5]})()",
      ),
    );
    before = selection.selection_id;
    await send("Input.dispatchMouseEvent", {
      type: "mousePressed",
      x: rectangle[0],
      y: rectangle[1],
      button: "left",
      clickCount: 1,
    });
    await send("Input.dispatchMouseEvent", {
      type: "mouseMoved",
      x: rectangle[2],
      y: rectangle[3],
      button: "left",
      buttons: 1,
    });
    await send("Input.dispatchMouseEvent", {
      type: "mouseReleased",
      x: rectangle[2],
      y: rectangle[3],
      button: "left",
      clickCount: 1,
    });
    selection = await selected(before);
    assert.deepEqual(selection.rows, [1, 2, 3]);
    assert(selection.fields.includes("f5"));
    check(
      "real scatter rectangle preserves actual coordinates and traceable row ids",
    );
    await focus("line");
    const lineCenter = await evaluate(
      view(
        "line",
        "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect();return [b.x+b.width/2,b.y+b.height/2]})()",
      ),
    );
    await send("Input.dispatchMouseEvent", {
      type: "mouseWheel",
      x: lineCenter[0],
      y: lineCenter[1],
      deltaY: -140,
      deltaX: 0,
    });
    await pause(200);
    assert(
      (await evaluate(
        view(
          "line",
          "c.getOption().dataZoom[0].end-c.getOption().dataZoom[0].start",
        ),
      )) < 100,
    );
    await click('section[data-block-id="line"] [data-action="reset-zoom"]');
    assert.equal(await evaluate(view("line", "c.getOption().dataZoom[0].start")), 0);
    assert.equal(await evaluate(view("line", "c.getOption().dataZoom[0].end")), 100);
    assert.equal(await evaluate(view("line", "section.querySelector('[data-action=reset-zoom]').hidden")), true);
    await click('section[data-block-id="line"] button[aria-pressed]');
    const interval = await evaluate(
      view(
        "line",
        "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=c.convertToPixel({seriesIndex:0},v.model.projections[0].value),q=c.convertToPixel({seriesIndex:0},v.model.projections[2].value);return [b.x+p[0]-3,b.y+90,b.x+q[0]+3,b.y+310]})()",
      ),
    );
    before = selection.selection_id;
    await send("Input.dispatchMouseEvent", {
      type: "mousePressed",
      x: interval[0],
      y: interval[1],
      button: "left",
      clickCount: 1,
    });
    await send("Input.dispatchMouseEvent", {
      type: "mouseMoved",
      x: interval[2],
      y: interval[3],
      button: "left",
      buttons: 1,
    });
    await send("Input.dispatchMouseEvent", {
      type: "mouseReleased",
      x: interval[2],
      y: interval[3],
      button: "left",
      clickCount: 1,
    });
    selection = await selected(before);
    assert.deepEqual(selection.rows, [0, 1, 2]);
    assert(
      selection.values.some(
        (v) => v?.value === "2026-11-29T00:00:00.123456789Z",
      ),
    );
    check("line range selection retains exact instants and context timezone");
    await focus("histogram");
    before = selection.selection_id;
    const binPoint = await evaluate(
      view(
        "histogram",
        "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=v.model.projections.at(-1),q=c.convertToPixel({seriesIndex:p.seriesIndex},p.value);return [b.x+q[0],b.y+q[1]]})()",
      ),
    );
    await clickPoint(binPoint);
    selection = await selected(before);
    assert.equal(selection.range.upper_inclusive, true);
    assert.equal(selection.range.lower_inclusive, true);
    assert.equal(selection.range.field_id, "f2");
    assert.equal(Number(selection.range.upper.value), 100);
    check("wheel zoom and histogram selection keep true final-bin closure");
    await focus("heatmap");
    before = selection.selection_id;
    const heatPoint = await evaluate(
      view(
        "heatmap",
        "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=v.model.projections[0],q=c.convertToPixel({seriesIndex:0},p.value);return [b.x+q[0],b.y+q[1]]})()",
      ),
    );
    await clickPoint(heatPoint);
    selection = await selected(before);
    assert.deepEqual(selection.rows, [0]);
    check("heatmap cell selection preserves dimensions");
    // Real hover reaches the common exact-value tooltip.
    await send("Input.dispatchMouseEvent", {
      type: "mouseMoved",
      x: heatPoint[0],
      y: heatPoint[1],
    });
    await wait(
      () =>
        evaluate(
          `document.querySelector('section[data-block-id="heatmap"] .artifact-chart').textContent.includes('9007199254740993')`,
        ),
      "tooltip exact value",
    );
    for (const kind of ["pie", "box", "stack"]) {
      await focus(kind);
      before = selection.selection_id;
      const point = await evaluate(
        view(
          kind,
          kind === "pie"
            ? "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=c.getModel().getSeriesByIndex(0).getData().getItemLayout(4),angle=(p.startAngle+p.endAngle)/2,r=(p.r0+p.r)/2;return [b.x+p.cx+Math.cos(angle)*r,b.y+p.cy+Math.sin(angle)*r]})()"
            : kind === "box"
              ? "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=c.convertToPixel({seriesIndex:0},v.model.projections[0].value);return [b.x+p[0],b.y+p[1]]})()"
              : "(()=>{const b=section.querySelector('.artifact-chart').getBoundingClientRect(),p=c.getModel().getSeriesByIndex(0).getData().getItemLayout(4);return [b.x+p.x+p.width/2,b.y+p.y+p.height/2]})()",
        ),
      );
      assert(point.every(Number.isFinite));
      await clickPoint(point);
      selection = await selected(before);
      assert.deepEqual(selection.rows, kind === "box" ? [0] : [4]);
    }
    check(
      "pie categories, box groups and normalized stack select actual saved rows",
    );
    await focus("line");
    before = selection.selection_id;
    const legend = await evaluate(
      view(
        "line",
        "(()=>{const b=[...section.querySelectorAll('svg text')].find(e=>e.textContent==='系列A').getBoundingClientRect();return [b.x+b.width/2,b.y+b.height/2]})()",
      ),
    );
    await clickPoint(legend);
    selection = await selected(before);
    assert.deepEqual(selection.rows, [5]);
    check("actual legend series selection preserves NULL rows");
    calls.push(...(await evaluate("window.__artifactCalls")));
  }
  await load(fixture.empty);
  assert.match(await evaluate("document.body.textContent"), /保存结果为空/);
  assert.match(
    await evaluate("document.body.textContent"),
    /总量为零或无有效值/,
  );
  calls.push(...(await evaluate("window.__artifactCalls")));
  check("empty and zero-total charts remain explicit");
  await load(fixture.many);
  assert.equal(
    await evaluate("document.querySelectorAll('tbody tr').length"),
    50,
  );
  await click(
    'section[data-block-id="many"] .table-controls button:nth-of-type(2)',
  );
  assert.match(
    await evaluate("document.querySelector('tbody').textContent"),
    /9007199254741043/,
  );
  await click('section[data-block-id="many"] th:nth-child(2) button');
  await click('section[data-block-id="many"] th:nth-child(2) button');
  await evaluate(
    `(()=>{const field=document.querySelector('select[aria-label="筛选字段"]');field.value='0';field.dispatchEvent(new Event('input'));for(const [name,text] of [['下界','9007199254741115'],['上界','9007199254741117']]){const e=document.querySelector('input[aria-label="'+name+'"]');e.value=text;e.dispatchEvent(new Event('input'))}})()`,
  );
  assert.equal(
    await evaluate("document.querySelectorAll('tbody tr').length"),
    3,
  );
  assert.match(
    await evaluate("document.querySelector('tbody tr').textContent"),
    /9007199254741117/,
  );
  let before = await evaluate(
    "document.querySelector('#selection').dataset.selectionId",
  );
  await click("tbody tr button");
  const last = await selected(before);
  assert.deepEqual(last.rows, [124]);
  assert.equal(last.values[0].value, "9007199254741117");
  const beforeDetails=await evaluate(`document.querySelector('main').getBoundingClientRect().height`);
  await evaluate(`Object.defineProperty(navigator,'clipboard',{value:{writeText:async text=>window.__selectionCopy=text}})`);
  await click('#selection-entry .ui-help-trigger');
  await wait(()=>evaluate(`!!document.querySelector('dialog.ui-dialog[open]')`),'selection details');
  assert.deepEqual(await evaluate(`JSON.parse(document.querySelector('dialog.ui-dialog[open] pre').textContent)`),last);
  await click('dialog.ui-dialog[open] .ui-dialog-header button');
  await wait(()=>evaluate(`!!window.__selectionCopy`),'copy selected details');
  assert.deepEqual(JSON.parse(await evaluate('window.__selectionCopy')),last);
  await click('dialog.ui-dialog[open] [aria-label^="关闭"]');
  assert.equal(await evaluate(`document.querySelector('main').getBoundingClientRect().height`),beforeDetails);
  assert(await evaluate(`document.activeElement.matches('#selection-entry .ui-help-trigger')`));
  check('selection details copy and focus preserve report layout');
  calls.push(...(await evaluate("window.__artifactCalls")));
  check(
    "full pagination, exact integer sort/range filter and original row selection",
  );
  await evaluate(`(async()=>{
    const {renderBlock}=await import('/artifacts/component.js');
    const n=value=>({type:'float64',value:String(value)}),s=value=>({type:'string',value});
    const host=document.createElement('section');host.id='declared-controls';document.querySelector('main').append(host);
    const data={evidence_kind:'data',basis:{scope:'complete'},fields:['partition','x','y','other'].map(field_id=>({field_id,name:field_id})),
      rows:[[s('train'),n(1),n(2),n(3)],[s('validation'),n(2),n(4),n(6)],[s('validation'),n(3),n(6),n(9)]]};
    const block={kind:'scatter',title:'已保存分区',mapping:{x:'x',y:'y'},controls:[
      {control_id:'partition',kind:'filter',field_id:'partition',label:'评价分区',default:1,
        options:[{label:'训练',value:s('train')},{label:'验证',value:s('validation')}]},
      {control_id:'axis',kind:'mapping',role:'y',label:'纵轴',default:1,
        options:[{label:'实际',value:'y'},{label:'另一字段',value:'other'}]},
      {control_id:'single',kind:'mapping',role:'x',label:'固定横轴',default:0,options:[{label:'x',value:'x'}]}]};
    window.__declared=renderBlock(host,block,data,{showDataTable:false,onSelection:value=>window.__declaredChosen=value});
  })()`);
  assert.equal(await evaluate(`document.querySelectorAll('#declared-controls [data-view-control]').length`),2);
  assert.equal(await evaluate(`document.querySelectorAll('#declared-controls [data-view-control=single]').length`),0);
  assert.deepEqual(await evaluate(`document.querySelector('#declared-controls').artifactView.model.option.series[0].data.map(p=>[p.rowIndex,p.value])`),[[1,[2,6]],[2,[3,9]]]);
  await evaluate(`document.querySelector('#declared-controls [data-view-control=partition]').value='0';document.querySelector('#declared-controls [data-view-control=partition]').dispatchEvent(new Event('change'))`);
  assert.deepEqual(await evaluate(`document.querySelector('#declared-controls').artifactView.model.option.series[0].data.map(p=>p.rowIndex)`),[0]);
  await evaluate(`document.querySelector('#declared-controls [data-view-control=partition]').value='1';document.querySelector('#declared-controls [data-view-control=partition]').dispatchEvent(new Event('change'))`);
  for (const width of [1366,1024,768]) for (const dark of [false,true]) {
    await send('Emulation.setDeviceMetricsOverride',{width,height:900,deviceScaleFactor:1,mobile:false});
    await evaluate(`document.documentElement.classList.toggle('dark',${dark})`);
    await pause(70);
    assert(await evaluate('document.documentElement.scrollWidth<=innerWidth'),`declared controls overflow ${width}`);
    assert.equal(await evaluate(`document.querySelector('#declared-controls').artifactView.model.option.series[0].data.length`),2);
    await evaluate(`document.querySelector('#declared-controls').scrollIntoView({block:'start'})`);
    await writeFile(path.join(evidence,`declared-${width}-${dark?'dark':'light'}.png`),Buffer.from((await send('Page.captureScreenshot',{format:'png'})).data,'base64'));
  }
  await evaluate(`document.querySelector('#declared-controls [aria-label="选择图形记录"]').focus()`);
  assert(await evaluate(`document.activeElement.matches('#declared-controls [aria-label="选择图形记录"]')`));
  for (const type of ['keyDown','keyUp']) await send('Input.dispatchKeyEvent',{
    type,key:'Enter',code:'Enter',windowsVirtualKeyCode:13,nativeVirtualKeyCode:13,...(type==='keyDown'?{text:'\r'}:{})});
  await wait(()=>evaluate(`!!document.querySelector('#declared-controls dialog[open]')`),'keyboard record picker');
  await evaluate(`document.querySelector('#declared-controls dialog[open] [data-row-index="1"]').focus()`);
  for (const type of ['keyDown','keyUp']) await send('Input.dispatchKeyEvent',{
    type,key:'Enter',code:'Enter',windowsVirtualKeyCode:13,nativeVirtualKeyCode:13,...(type==='keyDown'?{text:'\r'}:{})});
  assert.deepEqual(await evaluate('window.__declaredChosen.rows'),[1]);
  await evaluate(`document.querySelector('#declared-controls dialog[open]').close();window.__declared.dispose();document.querySelector('#declared-controls').remove()`);
  check('declared controls, six viewport/theme combinations and keyboard picking retain original row identity');
  await evaluate(`(async()=>{
    const {renderBlock}=await import('/artifacts/component.js'),n=value=>({type:'float64',value:String(value)});
    const host=document.createElement('section');host.id='outlier-selection';document.querySelector('main').append(host);
    window.__outlierView=renderBlock(host,{kind:'box',mapping:{group:'g',lower:'lo',q1:'q1',median:'m',q3:'q3',upper:'hi',outlier:'o',row_id:'r'}},
      {evidence_kind:'data',basis:{scope:'complete'},fields:['g','lo','q1','m','q3','hi','o','r'].map(field_id=>({field_id})),
        rows:[[{type:'string',value:'A'},n(1),n(2),n(3),n(4),n(5),null,null],
          [{type:'string',value:'A'},null,null,null,null,null,n(100),n(42)]]},
      {showDataTable:false,onSelection:value=>window.__outlierChosen=value});
    window.__outlierView.chart.trigger('legendselectchanged',{selected:{'箱线':true,'离群点':true}});
  })()`);
  assert.deepEqual(await evaluate('window.__outlierChosen.rows'),[1]);
  await evaluate(`window.__outlierView.dispose();document.querySelector('#outlier-selection').remove()`);
  check('box legend selection excludes summary rows without a sample identity');
  const resources = await evaluate(
    "performance.getEntriesByType('resource').map(e=>e.name)",
  );
  assert(resources.every((url) => new URL(url).origin === base));
  const allowed = new Set([
    "get_report",
    "get_evidence",
    "save_selection",
    "get_selection",
    "get_artifact_image",
  ]);
  assert(
    calls.every((name) => allowed.has(name)),
    calls,
  );
  assert.deepEqual(browser.exceptions, []);
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify(
      {
        status: "passed",
        checks,
        selected: checks.length,
        executed: checks.length,
        passed: checks.length,
        failed: 0,
        skipped: 0,
        calls,
        selection_id: last.selection_id,
      },
      null,
      2,
    ),
  );
  console.log(
    "PASS isolated reader uses saved artifacts only, no Agent, source query or external resources",
  );
} finally {
  await browser.close();
}
