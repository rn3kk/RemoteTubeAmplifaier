'use strict';
const el = document.getElementById.bind(document);
let state, pending = false, band = 14000, tciConfigDirty = false;
const instruments = [
  ['anode','Анодный ток','мА',0,1000,850,900],
  ['screen','Вторая сетка · IG2','мА',0,80,55,70],
  ['grid','Первая сетка','мА',-1,1],
  ['power','Выходная мощность','Вт',0,1500]
];
function button(parent, label, action) {
  const b = document.createElement('button');
  b.textContent = label;
  b.onclick = action;
  parent.append(b);
  return b;
}
const compactNames={anode:'Анод',screen:'Сетка 2',grid:'Сетка 1',power:'Мощность'};
for (const [key,name,unit,min,max] of instruments) {
  const zeroMark=key==='grid'?'<b class="zero-mark" id="gridZero" hidden></b>':'';
  el('meters').insertAdjacentHTML('beforeend', '<article class="meter"><b class="meter-name"><span class="meter-full">'+name+'</span><span class="meter-short">'+compactNames[key]+'</span></b><div class="track track-'+key+'"><i id="'+key+'Bar"></i>'+zeroMark+'</div><output class="reading"><span id="'+key+'">—</span><em>'+unit+'</em></output></article>');
}
let currentTab = 0;
function tab(index) {
  const previous = currentTab;
  currentTab = index;
  el('work').hidden = index !== 1;
  el('service').hidden = index !== 2;
  el('diagnostics').hidden = index !== 3;
  el('logs').hidden = index !== 4;
  for (const [i,b] of [...document.querySelectorAll('nav button')].entries())
    b.classList.toggle('selected',i === index);
  if(index===1 && previous!==1) request('mode?tuning=1');
  else if(previous===1 && index!==1) request('mode?tuning=0');
}
for (const [i,title] of ['Работа','Настройка','Сервис','Диагностика','Журнал'].entries())
  button(document.querySelector('nav'),title,function(){tab(i);});
tab(0);
for (const [key,name] of Object.entries({tx:'Передача',trip:'Авария','ig2-trip':'Перегрузка IG2',clear:'Устранить причину',warmup:'Прогрев',cooling:'Охлаждение',advance:'+1 мин',ready:'Готовность'})) {
  const b = button(el('events'),name,function(){request('demo?event='+key);});
  b.id = 'event-'+key;
}
const bands = [[160,1800,2000],[80,3500,3800],[40,7000,7200],[30,10100,10150],[20,14000,14350],[17,18075,18175],[15,21000,21450],[12,24900,25000],[10,28000,29700]];
function showBand(start,end) {
  band = start;
  el('cells').replaceChildren();
  for (let f=start;f<=end;f+=25)
    button(el('cells'),String(f),function(){request('select?freq='+f);});
  if (state) render(state);
}
for (const [m,start,end] of bands)
  button(el('bands'),m+' м',function(){showBand(start,end);}).dataset.start = start;
showBand(14000,14350);
el('control-manual').onclick = function(){request('control?mode=manual');};
el('control-auto').onclick = function(){request('control?mode=auto');};
el('ig2Calibrate').onclick = function(){
  if(confirm('Подтвердите, что ВЧ на входе отсутствует. Во время калибровки PTT будет имитирован.')) request('ig2/calibrate?confirm=1');
};
el('ig2Cancel').onclick = function(){request('ig2/cancel');};
function validTciHost(host) {
  const parts=host.split('.');
  if(parts.length!==4) return false;
  for(const part of parts) if(!/^(0|[1-9][0-9]{0,2})$/.test(part) || Number(part)>255) return false;
  return Number(parts[0])>=1 && Number(parts[0])<=223;
}
el('tciHost').oninput = function(){tciConfigDirty=true;};
el('tciPort').oninput = function(){tciConfigDirty=true;};
el('tciEnabled').onchange = function(){tciConfigDirty=true;};
el('tciSave').onclick = function(){
  const host=el('tciHost').value.trim();
  const port=Number(el('tciPort').value);
  const enabled=el('tciEnabled').checked;
  const changed=!state||!state.tci||host!==state.tci.host||port!==state.tci.port||enabled!==state.tci.enabled;
  if((enabled && !validTciHost(host)) || !Number.isInteger(port) || port<1 || port>65535 || (!enabled && host && !validTciHost(host))) {
    el('message').textContent='Введите канонический IPv4-адрес и порт от 1 до 65535.';
    return;
  }
  request('tci?host='+encodeURIComponent(host)+'&port='+port+'&enabled='+Number(enabled),function(){
    tciConfigDirty=false;
    el('tciMessage').textContent='Настройки сохранены.';
    if(enabled&&changed) request('tci/link?up=1');
  });
};
el('tciDrop').onclick = function(){request('tci/link?up=0');};
el('tciRestore').onclick = function(){request('tci/link?up=1');};
for(const b of document.querySelectorAll('.tci-frequency')) b.onclick=function(){request('tci/frequency?freq='+this.dataset.freq);};
function move(key,value){request('move?'+key+'='+value);}
for (const [key,title] of [['cap','КПЕ'],['vario','Вариометр']]) {
  const box = document.createElement('div');
  box.innerHTML = '<div class="line">'+title+'<output id="'+key+'Value"></output></div><input aria-label="'+title+'" type="range" id="'+key+'" min="0" max="4095"><div class="steps"></div>';
  el('axes').append(box);
  const slider = el(key);
  let lastUpdate = 0;
  slider.oninput = function(){
    el(key+'Value').textContent = this.value;
    if (!pending && performance.now()-lastUpdate > 90) {
      lastUpdate = performance.now();
      move(key,this.value);
    }
  };
  slider.onchange = function(){move(key,this.value);};
  for (const step of [-100,-10,-1,1,10,100])
    button(box.lastChild,(step>0?'+':'')+step,function(){move(key,Math.max(0,Math.min(4095,state[key]+step)));});
}
for (let i=1;i<=5;i++) button(el('sw'),i,function(){move('sw',i);});
el('lf').onchange = function(){move('lf',Number(this.checked));};
el('save').onclick = function(){request('save');};
el('restore').onclick = function(){request('reset');};
el('reset').onclick = function(){request('protection/reset');};
el('powerButton').onclick = function(){request('power?on='+Number(state.amp==='off'));};
el('scan').onclick = function(){el('found').textContent='ID 1 · КПЕ     /     ID 2 · Вариометр     /     ID 3 · БМЗ';};
el('home').onclick = function(){move('sw',1);};
function render(s) {
  state=s;
  const locked = s.amp!=='ready'||s.protectLatched||s.ig2.active;
  const names={ready:'Готов',warmup:'Прогрев',cooling:'Охлаждение',off:'Выключен'};
  const timer = new Date(s.remaining*1000).toISOString().slice(14,19);
  el('status').textContent = (s.protectLatched?'Защита · ':'')+names[s.amp]+(s.remaining?' '+timer:'');
  el('control-manual').classList.toggle('selected',s.control==='manual');
  el('control-auto').classList.toggle('selected',s.control==='auto');
  if(!tciConfigDirty) {
    el('tciEnabled').checked=s.tci.enabled;
    el('tciHost').value=s.tci.host;
    el('tciPort').value=s.tci.port;
  }
  el('tciStatus').textContent=s.tci.link&&s.tci.running?'подключена':'отключена';
  el('tciSetupStatus').textContent=s.tci.link&&s.tci.running?'подключена':'отключена';
  el('tciIndicator').textContent=s.control!=='auto'?'Вручную':(!s.tci.link||!s.tci.running?'Авто TCI · нет связи':(s.tci.fresh?'Авто TCI · связь есть':'Авто TCI · ожидает частоту'));
  el('tciIndicator').classList.toggle('connected',s.control==='auto'&&s.tci.link&&s.tci.running&&s.tci.fresh);
  el('tciIndicator').classList.toggle('disconnected',s.control==='auto'&&(!s.tci.link||!s.tci.running||!s.tci.fresh));
  el('control-manual').disabled=s.ig2.active;
  el('control-auto').disabled=s.ig2.active;
  el('tciSave').disabled=locked||!!s.tx;
  el('tciRestore').disabled=!s.tci.enabled||!!s.tx;
  el('tciDrop').disabled=!s.tci.link;
  for(const b of document.querySelectorAll('.tci-frequency'))
    b.disabled=!s.tci.enabled||!s.tci.link||!s.tci.running;
  el('freq').textContent = (s.freq/1000).toFixed(3)+' МГц';
  el('powerButton').textContent = s.amp==='off'?'Включить':'Выключить';
  el('powerButton').disabled = s.amp==='cooling';
  el('ptt').textContent = s.pttAllowed?'PTT разрешён':(s.ig2.active?'PTT калибровки':(s.ig2.calibrated?'PTT запрещён':'Требуется калибровка IG2'));
  el('tx').classList.toggle('live',s.tx);
  el('event-tx').textContent = s.tx?'Завершить TX':'Передача';
  el('event-tx').disabled = s.ig2.active||(!s.tx&&!s.pttAllowed);
  for (const key of ['warmup','cooling','ready'])
    el('event-'+key).disabled = s.protectLatched;
  el('event-ig2-trip').disabled=!s.tx||s.ig2.active;
  el('event-trip').disabled = s.causeActive;
  el('event-clear').hidden = !s.causeActive;
  el('alarm').hidden = !s.protectLatched;
  el('cause').textContent = (s.causeActive?(s.ig2.fault?'Перегрузка второй сетки':'Перегрузка по анодному току'):'Причина устранена')+' · PTT заблокирован · Анодное снято';
  el('reset').disabled = s.causeActive;
  for (const [k,name,unit,min,max,warn,danger] of instruments) {
    const value=s[k];
    const decimals=k==='grid'?2:(k==='screen'?1:0);
    const display=el(k);
    display.textContent=value===null?'—':value.toFixed(decimals);
    display.style.color=value!==null&&(value>danger||(k==='screen'&&value>=danger))?'#ff8277':value!==null&&value>warn?'#efbf70':'';
    const bar=el(k+'Bar');
    const pct=value===null?0:Math.max(0,Math.min(100,100*(value-min)/(max-min)));
    const midpoint=(min<0&&max>0)?100*(0-min)/(max-min):0;
    if(value===null) {
      bar.style.clipPath='inset(0 100% 0 0)';
    } else if(min<0&&max>0&&pct<midpoint) {
      bar.style.clipPath='inset(0 50% 0 '+pct+'%)';
    } else if(min<0&&max>0) {
      bar.style.clipPath='inset(0 '+(100-pct)+'% 0 50%)';
    } else {
      bar.style.clipPath='inset(0 '+(100-pct)+'% 0 0)';
    }
    if(k==='grid') el('gridZero').hidden=value===null;
  }
  for (const k of ['cap','vario']) if (!el(k).matches(':active')) {
    el(k).value=s[k];
    el(k+'Value').textContent=s[k];
  }
  el('lf').checked=s.lf;
  for (const b of el('sw').children) b.classList.toggle('selected',+b.textContent===s.sw);
  for (const b of el('bands').children) b.classList.toggle('selected',+b.dataset.start===band);
  for (const b of el('cells').children) {
    b.classList.toggle('selected',+b.textContent===s.freq);
    b.classList.toggle('saved',s.saved.includes(+b.textContent));
  }
  for (const b of document.querySelectorAll('#tune button,#tune input,#cells button,#scan,#home,#tciEnabled,#tciHost,#tciPort')) b.disabled=locked;
  el('tciSave').disabled=!!s.tx||s.ig2.active;
  for(const b of document.querySelectorAll('.tci-frequency'))
    b.disabled=!s.tci.enabled||!s.tci.link||!s.tci.running;
  if (s.tx) {
    for (const b of document.querySelectorAll('#cells button,#sw button,#lf,#scan,#home,#tciEnabled,#tciHost,#tciPort,#tciSave,#tciRestore')) b.disabled=true;
  }
  el('ig2Calibrate').disabled=locked||!!s.tx||!s.pttAllowed&&s.ig2.calibrated;
  el('ig2Cancel').hidden=!s.ig2.active;
  el('ig2Cancel').disabled=!s.ig2.active;
  el('ig2Status').textContent=s.ig2.status;
  el('ig2Progress').textContent=s.ig2.progress+'%';
  el('ig2Timer').textContent=s.ig2.active?(s.ig2.remaining+' с'):s.ig2.phase==='complete'?'Завершено':'—';
  el('ig2Relay').textContent=s.ig2.relay8Request?'запрос реле 8 через '+s.ig2.relayPath:'нет';
  el('ig2Raw').textContent=s.ig2.rawMa===null?'—':s.ig2.rawMa.toFixed(2)+' мА';
  el('ig2Idle').textContent=s.ig2.idleMa===null?'—':s.ig2.idleMa.toFixed(2)+' мА';
  el('ig2Threshold').textContent=s.ig2.thresholdMa.toFixed(0)+' мА скорректированного тока';
  el('ig2RawThreshold').textContent=s.ig2.rawThresholdMa===null?'порог сырого тока —':('порог сырого тока '+s.ig2.rawThresholdMa.toFixed(2)+' мА');
  el('ig2Result').textContent=s.ig2.correctedMa===null?'—':s.ig2.correctedMa.toFixed(2)+' мА скорректированного тока';
  el('ig2Error').textContent=s.ig2.error;
  el('positions').textContent='КПЕ   '+s.cap+'\nВариометр   '+s.vario+'\nБМЗ   '+s.sw;
  el('diagnostics').textContent='Состояние имитатора\nАнодное напряжение   '+(s.hv?'включено':'снято')+'\nСигнал защиты   '+(s.causeActive?'активен':'нет')+'\nЗапрос PTT   '+(s.tx?'активен':'нет')+'\n'+el('positions').textContent;
  el('logs').textContent=s.logs.join('\n')||'Журнал пуст';
}
let commands=Promise.resolve();
function request(path,onSuccess) {
  commands=commands.then(async function(){
    pending=true;
    try {
      const response=await fetch('/api/'+(path||'state'),{method:path?'POST':'GET',signal:AbortSignal.timeout(4000)});
      const data=await response.json();
      render(data);
      if(path || el('message').dataset.offline) el('message').textContent=data.error||'';
      if(response.ok && path && typeof onSuccess==='function') onSuccess(data);
      delete el('message').dataset.offline;
    } catch {
      el('message').dataset.offline='1';
      el('message').textContent='Нет связи с имитатором. Показания недоступны.';
      for(const [k] of instruments) {
        el(k).textContent='—';
        el(k+'Bar').style.clipPath='inset(0 100% 0 0)';
        if(k==='grid') el('gridZero').hidden=true;
      }
      el('tx').classList.remove('live');
      el('ptt').textContent='PTT неизвестен';
      el('status').textContent='Нет связи';
    } finally {pending=false;}
  });
}
request();
setInterval(function(){if(!pending) request();},600);
