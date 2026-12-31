const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
class Element {
  constructor() { this.textContent=''; this.value=''; this.hidden=false; this.disabled=false; this.checked=false; this.classList={toggle(){}}; }
  append() {} appendChild() {} addEventListener() {}
  setAttribute(n,v) { this[n]=v; }
  getAttribute(n) { return this[n] === undefined ? null : this[n]; }
  querySelectorAll() { return []; }
}
const elements=new Map();
function el(id) { if (!elements.has(id)) elements.set(id,new Element()); return elements.get(id); }
const timeouts=[], intervals=[], requests=[];
let online=false;
const state={api:18,amp:'ready',freq:7100,swmax:0,remain:0,control:'manual',measurements:null, power:true, anode:true, pttOutput:true, pttAllowed:true, pttReason:'готов'};
const context=vm.createContext({
  document:{getElementById:el,createElement(){return new Element();},querySelectorAll(){return [el('power')];}},
  window:{addEventListener(){}}, navigator:{}, location:{}, URLSearchParams, Date, TypeError, Error, console,
  setTimeout(fn,delay){timeouts.push({fn,delay}); return timeouts.length;},
  setInterval(fn,delay){intervals.push({fn,delay}); return intervals.length;}, clearInterval(){},
  async fetch(url,options){
    requests.push({url,options});
    if (!online) throw new TypeError('offline');
    return {ok:true,async json(){return url==='/api/table'?[{name:'test',points:[[7100,0,0,false]]}]:state;}};
  }
});
async function settle(){for(let i=0;i<30;i++) await Promise.resolve();}
async function main(){
  vm.runInContext(fs.readFileSync('esp32-backend/data/app.js','utf8'),context);
  await settle();
  assert.equal(requests.filter(r=>r.url==='/api/table').length,1);
  assert.equal(el('power').disabled,true);
  assert.equal(el('ampstate').textContent,'Нет связи');
  assert.equal(el('save').disabled, true);
  assert.equal(el('unsaved').textContent, 'Нет связи с контроллером');
  assert.equal(el('c-ptt').textContent,'PTT?');
  assert.equal(el('c-anode').textContent,'Анодное 3000 В: нет данных');
  assert.equal(el('txallow').textContent,'PTT: нет данных');
  assert.equal(el('freq').textContent,'—');
  const html = fs.readFileSync('esp32-backend/data/index.html', 'utf8');
  assert.match(html, /id="page-tab-help" data-tab="help"/);
  assert.match(html, /id="tab-help" data-panel="help" hidden/);
  const diagram = /<svg [^>]*class="amp-map"[\s\S]*?<\/svg>/;
  const docs = fs.readFileSync('docs/scheme.html', 'utf8');
  assert.match(html, diagram);
  assert.match(docs, diagram);
  assert.equal(html.match(diagram)[0], docs.match(diagram)[0], 'Both wiring diagrams must match');
  const beforeHelp = requests.length;
  context.selectPageTab('help');
  assert.equal(el('tab-help').hidden, false);
  assert.equal(el('page-tab-help')['aria-selected'], 'true');
  assert.equal(el('tab-work').hidden, true);
  context.selectPageTab('work');
  assert.equal(el('tab-help').hidden, true);
  assert.equal(el('tab-work').hidden, false);
  assert.equal(requests.length, beforeHelp, 'Offline help must not contact the controller');
  assert.equal(timeouts.length,1);
  await assert.rejects(vm.runInContext("post('/api/power')",context),TypeError);
  assert.equal(requests.filter(r=>r.options && r.options.method==='POST').length,0);
  timeouts.shift().fn(); await settle();
  assert.equal(requests.filter(r=>r.url==='/api/table').length,2);
  assert.equal(timeouts.length,1);
  online=true; timeouts.shift().fn(); await settle();
  assert.equal(requests.filter(r=>r.url==='/api/table').length,3);
  assert.equal(el('power').disabled,false);
  assert.equal(el('ampstate').textContent,'Усилитель включён');
  assert.equal(el('c-ptt').textContent,'TX');
  assert.equal(el('c-anode').textContent,'Анодное 3000 В: вкл');
  assert.equal(el('txallow').textContent,'PTT разрешён');
  assert.equal(el('c-ptt').className,'chip bad');
  assert.equal(el('ptt-relay').textContent,'Реле 6: вкл');
  assert.match(el('ptt-info-text').textContent,/TX/);
  assert.equal(vm.runInContext('controllerAvailable',context),true);
  const refresh=vm.runInContext('refresh',context);
  assert.equal(intervals.filter(i=>i.fn===refresh).length,1);
  await vm.runInContext('loadTable()',context);
  assert.equal(requests.filter(r=>r.url==='/api/table').length,3);
  online=false; intervals.find(i=>i.fn===refresh).fn(); await settle();
  assert.equal(el('power').disabled,true);
  assert.equal(el('ampstate').textContent,'Нет связи');
  assert.equal(el('save').disabled, true);
  assert.equal(el('unsaved').textContent, 'Нет связи с контроллером');
  assert.equal(el('c-ptt').textContent,'PTT?');
  await assert.rejects(vm.runInContext("post('/api/power')",context),TypeError);
  assert.equal(requests.filter(r=>r.options && r.options.method==='POST').length,0);
  online=true; intervals.find(i=>i.fn===refresh).fn(); await settle();
  assert.equal(el('power').disabled,false);
  assert.equal(el('ampstate').textContent,'Усилитель включён');
  assert.equal(el('c-ptt').textContent,'TX');
  assert.equal(intervals.filter(i=>i.fn===refresh).length,1);
  const reason = el('measurement-reason');
  state.protectLatched = true;
  el('bar-anode').style = {};
  state.measurements = {criticalCauses: 0x4000, anodeMa: 5, screenMa: 4, powerUa: 2, powerScale: 10,
    peaks: {windowMs: 250, anodeMa: 950, gridMa: -0.875, screenMa: null, powerUa: 98, powerW: 980}};
  refresh(); await settle();
  assert.equal(el('trip-peaks').hidden, false);
  assert.match(el('trip-peaks').textContent, /250 мс/);
  assert.equal(el('measure-anode').textContent, '950.0');
  assert.equal(el('bar-anode').style.clipPath, 'inset(0 5% 0 0)');
  assert.equal(el('measure-grid').textContent, '-0.875');
  assert.equal(el('measure-screen').textContent, '—');
  assert.equal(el('measure-power').textContent, '980.0');
  assert.equal(el('power-raw-current').textContent, '2.0');
  state.measurements.anodeMa = 10;
  refresh(); await settle();
  assert.match(reason.textContent, /CRITICAL INA3221 .*GPIO16/);
  assert.doesNotMatch(reason.textContent, /GPIO43/);
  state.measurements.criticalCauses = 0x4380;
  refresh(); await settle();
  assert.match(reason.textContent, /GPIO16.*анод.*вторая сетка.*канал мощности/);
  online = false;
  refresh(); await settle();
  assert.match(reason.textContent, /Нет связи/);
  assert.doesNotMatch(reason.textContent, /GPIO/);
  online = true;
  assert.equal(el('trip-peaks').hidden, true);
  state.measurements.criticalCauses = 0;
  refresh(); await settle();
  assert.match(reason.textContent, /Причина не определена/);
  assert.equal(el('measure-anode').textContent, '950.0');
  state.protectLatched = false;
  refresh(); await settle();
  assert.doesNotMatch(reason.textContent, /Причин|GPIO/);
  assert.equal(el('measurement-reset').disabled, true);
  assert.equal(el('trip-peaks').hidden, true);
  assert.equal(el('measure-anode').textContent, '10.0');
  const m = state.measurements;
  Object.assign(m, {configured:true, ina226:'ok', ina3221:'ok', gridMa:0.25,
    screenCalibrated:true, screenRawMa:34, anodeLimitSet:true, screenLimitSet:true, powerW:20});
  for (const name of ['anode','screen','grid','power'])
    assert.ok(html.includes('id="warning-'+name+'"'));
  m.ina226='i2c_nack';
  refresh(); await settle();
  assert.equal(el('warning-grid').textContent,'Измерение недоступно');
  assert.equal(el('measure-grid').textContent,'—');
  assert.equal(el('measure-anode').textContent,'10.0');
  assert.equal(el('warning-screen').hidden,true);
  m.ina226='ok'; m.ina3221='i2c_timeout';
  refresh(); await settle();
  assert.equal(el('warning-grid').hidden,true);
  assert.equal(el('measure-grid').textContent,'0.250');
  assert.equal(el('measure-anode').textContent,'—');
  assert.equal(el('power-raw-current').textContent,'—');
  assert.equal(el('measure-power').textContent,'—');
  assert.equal(el('warning-power').textContent,'Измерение недоступно');
  for (const name of ['anode','screen'])
    assert.equal(el('warning-'+name).textContent,'Датчик недоступен. Защита не подтверждена');
  state.protectLatched=true;
  refresh(); await settle();
  assert.equal(el('measure-power').textContent,'980.0');
  assert.equal(el('measure-anode').textContent,'950.0');
  assert.equal(el('warning-anode').hidden,false);
  state.protectLatched=false;
  m.ina3221='ok'; m.anodeLimitSet=false; m.screenLimitSet=false;
  refresh(); await settle();
  assert.equal(el('warning-anode').textContent,'Защита не подтверждена');
  assert.equal(el('warning-screen').textContent,'Защита не подтверждена');
  m.anodeLimitSet=true; m.screenLimitSet=true;
  m.ina3221='out_of_range'; m.powerUa=null; m.powerW=null;
  refresh(); await settle();
  assert.equal(el('warning-anode').hidden,true);
  assert.equal(el('warning-screen').hidden,true);
  assert.equal(el('warning-power').hidden,false);
  m.ina3221='ok'; m.powerUa=2; m.powerW=20;
  refresh(); await settle();
  assert.equal(el('warning-power').hidden,true);
  online=false;
  refresh(); await settle();
  for (const name of ['anode','screen','grid','power'])
    assert.equal(el('warning-'+name).hidden,true);
  console.log('UI reconnect test passed');
}
main().catch(error=>{console.error(error);process.exitCode=1;});
