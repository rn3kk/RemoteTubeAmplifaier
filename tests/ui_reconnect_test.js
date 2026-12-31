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
  assert.equal(el('c-ptt').textContent,'Реле PTT: нет данных');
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
  assert.equal(el('c-ptt').textContent,'Реле PTT: вкл');
  assert.equal(el('c-anode').textContent,'Анодное 3000 В: вкл');
  assert.equal(el('txallow').textContent,'PTT разрешён');
  assert.equal(vm.runInContext('controllerAvailable',context),true);
  const refresh=vm.runInContext('refresh',context);
  assert.equal(intervals.filter(i=>i.fn===refresh).length,1);
  await vm.runInContext('loadTable()',context);
  assert.equal(requests.filter(r=>r.url==='/api/table').length,3);
  online=false; intervals.find(i=>i.fn===refresh).fn(); await settle();
  assert.equal(el('power').disabled,true);
  assert.equal(el('ampstate').textContent,'Нет связи');
  assert.equal(el('c-ptt').textContent,'Реле PTT: нет данных');
  await assert.rejects(vm.runInContext("post('/api/power')",context),TypeError);
  assert.equal(requests.filter(r=>r.options && r.options.method==='POST').length,0);
  online=true; intervals.find(i=>i.fn===refresh).fn(); await settle();
  assert.equal(el('power').disabled,false);
  assert.equal(el('ampstate').textContent,'Усилитель включён');
  assert.equal(el('c-ptt').textContent,'Реле PTT: вкл');
  assert.equal(intervals.filter(i=>i.fn===refresh).length,1);
  console.log('UI reconnect test passed');
}
main().catch(error=>{console.error(error);process.exitCode=1;});
