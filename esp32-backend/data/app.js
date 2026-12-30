const API_VERSION = 17;  // должна совпадать с WWW_API_VERSION в прошивке
const TUNE_MAX = 2162;  // КПЕ и вариометр: 190° = 180° + 10° запас на проворот
const MAX_FOR = {cap: TUNE_MAX, vario: TUNE_MAX};
const STEPS = [-100, -10, -1, 1, 10, 100];
const SERVOS = [['cap', 'КПЕ'], ['vario', 'Вариометр']];
const buttons = {};
const bandOf = {};      // частота -> номер диапазона
const bandTabs = [];
const bandBoxes = [];
let shownBand = 0;
const switchButtons = [];
const sliders = {};
const labels = {};
const servoBoxes = {};  // блоки ручек КПЕ и вариометра
const target = {cap: 0, vario: 0};
let state = null;
let lastInput = 0;
let dirty = false;
let sending = false;
let remainUntil = 0;    // момент окончания текущего этапа включения
let tciFormDirty = false;
let tciSaving = false;
let logTabOpen = false;
let logsLoading = false;
let loggingSaving = false;
let measurementDirty = false;
let measurementSaving = false;
let controlSaving = false;
let targetFrequency = 0;

const $ = id => document.getElementById(id);

function showControl(s) {
  const supported = s.control === 'auto' || s.control === 'manual';
  const automatic = s.control === 'auto';
  $('control-auto').disabled = !supported || controlSaving;
  $('control-manual').disabled = !supported || controlSaving;
  $('control-auto').classList.toggle('active', automatic);
  $('control-manual').classList.toggle('active', !automatic);
  $('control-auto').setAttribute('aria-pressed', String(automatic));
  $('control-manual').setAttribute('aria-pressed', String(!automatic));
  let note = 'Ячейку усилителя выбираете кнопками. Режим настройки открывает управление приводами.';
  if (!supported) note = 'Для выбора режима обновите прошивку и файлы страницы.';
  else if (automatic) {
    note = 'Усилитель следует за RX1 / VFO A. Ячейка охватывает ±12,5 кГц.';
    if (s.autoTarget) note += ' Ячейка по TCI: ' + s.autoTarget + ' кГц.';
    if (s.tuning) note += ' Нажатие на ячейку задаёт её частоту трансиверу.';
    if (s.radioPending) note += ' Ожидается подтверждение ' + s.radioPending + ' кГц.';
    if (s.radioFailed) note += ' Частота не подтверждена. Повторите выбор ячейки в режиме настройки.';
  }
  $('control-note').textContent = note;
}

async function setControlMode(mode) {
  if (controlSaving) return;
  controlSaving = true;
  $('control-auto').disabled = true;
  $('control-manual').disabled = true;
  $('control-message').textContent = 'Сохранение режима...';
  try {
    const result = await post('/api/control?mode=' + mode);
    dirty = false;
    controlSaving = false;
    showState(result);
    $('control-message').textContent = '';
  } catch (error) {
    $('control-message').textContent = error instanceof TypeError ? 'Нет связи с контроллером.' : error.message;
  } finally {
    controlSaving = false;
    if (state) showControl(state);
  }
}

function chooseManualControl() { setControlMode('manual'); }
function chooseAutomaticControl() { setControlMode('auto'); }
$('control-manual').addEventListener('click', chooseManualControl);
$('control-auto').addEventListener('click', chooseAutomaticControl);

function canSelectCell() {
  return state && (typeof state.canSelect === 'boolean' ? state.canSelect : canTune());
}

function canEditCell() {
  return state && (typeof state.canEdit === 'boolean' ? state.canEdit : canTune());
}

function showLogging(s) {
  const supported = typeof s.logsEnabled === 'boolean';
  $('logging').disabled = !supported || loggingSaving;
  if (!loggingSaving && supported) $('logging').checked = s.logsEnabled;
  if (!supported) $('log-message').textContent = 'Для журнала обновите прошивку и файлы страницы.';
}

function selectLogTab(open) {
  const dialog = $("log-panel");
  if (logTabOpen === open) return;
  logTabOpen = open;
  if (open) {
    dialog.hidden = false;
    if (typeof dialog.showModal === "function") dialog.showModal();
    refreshLogs();
  } else {
    if (typeof dialog.close === "function") dialog.close();
    dialog.hidden = true;
  }
}

async function refreshLogs() {
  if (!logTabOpen || logsLoading) return;
  logsLoading = true;
  try {
    const response = await fetch('/api/logs', {cache: 'no-store'});
    if (!response.ok) throw new Error('Не удалось получить журнал: ' + response.status);
    const text = await response.text();
    if (logTabOpen) {
      const output = $('log-output');
      const atBottom = output.scrollHeight - output.scrollTop - output.clientHeight < 30;
      if (output.textContent !== text) {
        output.textContent = text;
        if (atBottom) output.scrollTop = output.scrollHeight;
      }
      if (!loggingSaving) $('log-message').textContent = text ? '' : 'Журнал пуст. Включите запись логов.';
    }
  } catch (error) {
    if (logTabOpen && !loggingSaving)
      $('log-message').textContent = error instanceof TypeError ? 'Нет связи с контроллером.' : error.message;
  } finally {
    logsLoading = false;
  }
}

async function saveLogging() {
  if (loggingSaving) return;
  const enabled = $('logging').checked;
  loggingSaving = true;
  $('logging').disabled = true;
  $('log-message').textContent = 'Сохранение...';
  try {
    const result = await post('/api/logs?enabled=' + (enabled ? 1 : 0));
    loggingSaving = false;
    showState(result);
    $('log-message').textContent = enabled ? 'Запись включена. Галка сохранена.' : 'Запись выключена. Галка сохранена.';
    refreshLogs();
  } catch (error) {
    if (state && typeof state.logsEnabled === 'boolean') $('logging').checked = state.logsEnabled;
    $('log-message').textContent = error instanceof TypeError ? 'Нет связи с контроллером.' : error.message;
  } finally {
    loggingSaving = false;
    $('logging').disabled = !state || typeof state.logsEnabled !== 'boolean';
  }
}

function openLogs() { selectLogTab(true); }
function closeLogs() { selectLogTab(false); }
function cancelLogs(event) { event.preventDefault(); closeLogs(); }
$("open-logs").addEventListener("click", openLogs);
$("close-logs").addEventListener("click", closeLogs);
$("log-panel").addEventListener("cancel", cancelLogs);
$('logging').addEventListener('change', saveLogging);
setInterval(refreshLogs, 1000);

function pos(v) {
  return v < 0 ? '-' : v;
}

function withDegrees(v) {
  return v + ' (' + (v * 360 / 4096).toFixed(1) + '°)';
}

function post(url) {
  return fetch(url, {method: 'POST'}).then(r => r.json().then(j => {
    if (!r.ok) throw new Error(j.error || ('ошибка ' + r.status));
    return j;
  }));
}

function showError(e) {
  $('error').textContent = e instanceof TypeError ? 'нет связи с контроллером' : e.message;
  if (e instanceof TypeError) {
    showMeasurements(null);
    chip('tci-link', 'bad', 'TCI: нет данных от контроллера');
    chip('tci-running', '', 'Трансивер: состояние неизвестно');
    $('tci-frequency').textContent = '—';
    $('tci-modulation').textContent = '—';
  }
}

const TCI_LINK_NAMES = {
  disabled: 'подключение отключено',
  connecting: 'подключение...',
  connected: 'соединение установлено',
  disconnected: 'нет связи, повторное подключение',
  error: 'ошибка подключения'
};

function showTci(s) {
  const tci = s.tci;
  $('tci-settings').hidden = !s.tuning || !tci;
  if (!tci) {
    chip('tci-link', '', 'TCI: обновите прошивку');
    chip('tci-running', '', 'Трансивер: состояние неизвестно');
    $('tci-frequency').textContent = '—';
    $('tci-modulation').textContent = '—';
    return;
  }
  const connected = tci.link === 'connected';
  const linkClass = connected ? 'on' : tci.link === 'connecting' ? 'wait' : tci.enabled ? 'bad' : '';
  chip('tci-link', linkClass, 'TCI: ' + (TCI_LINK_NAMES[tci.link] || 'состояние неизвестно'));
  const running = connected ? tci.running : null;
  chip('tci-running', running === true ? 'on' : '', 'Трансивер: ' +
    (running === true ? 'включён' : running === false ? 'выключен' : 'состояние неизвестно'));
  const valid = connected && running !== false;
  $('tci-frequency').textContent = valid && tci.frequency !== null ? (tci.frequency / 1000000).toFixed(6) : '—';
  $('tci-modulation').textContent = valid && tci.modulation ? tci.modulation : '—';
  // Опрос состояния не должен затирать введённый, но ещё не сохранённый адрес.
  if (!tciFormDirty && !tciSaving) {
    $('tci-host').value = tci.host;
    $('tci-port').value = tci.port;
    $('tci-enabled').checked = tci.enabled;
    $('tci-host').required = tci.enabled;
  }
}

function tciFormChanged() {
  tciFormDirty = true;
  $('tci-host').required = $('tci-enabled').checked;
  $('tci-message').textContent = 'Изменения ещё не сохранены.';
}

async function saveTciSettings(event) {
  event.preventDefault();
  if (tciSaving) return;
  const body = new URLSearchParams();
  body.set('host', $('tci-host').value.trim());
  body.set('port', $('tci-port').value);
  body.set('enabled', $('tci-enabled').checked ? '1' : '0');
  tciSaving = true;
  $('tci-fields').disabled = true;
  $('tci-message').textContent = 'Сохранение...';
  try {
    const response = await fetch('/api/tci', {method: 'POST', body: body});
    const result = await response.json();
    if (!response.ok) throw new Error(result.error || ('ошибка ' + response.status));
    tciFormDirty = false;
    tciSaving = false;
    showState(result);
    $('tci-message').textContent = 'Настройки подключения сохранены.';
  } catch (error) {
    $('tci-message').textContent = error instanceof TypeError ? 'Нет связи с контроллером.' : error.message;
  } finally {
    tciSaving = false;
    $('tci-fields').disabled = false;
  }
}

$('tci-settings').addEventListener('input', tciFormChanged);
$('tci-settings').addEventListener('submit', saveTciSettings);

function showTarget() {
  for (const [name] of SERVOS) {
    sliders[name].value = target[name];
    labels[name].textContent = withDegrees(target[name]);
  }
}

// На странице видны частоты только одного диапазона
function showBand(index) {
  shownBand = index;
  const current = state && state.freq in bandOf ? bandOf[state.freq] : -1;
  bandBoxes.forEach((box, i) => box.hidden = i !== index);
  bandTabs.forEach((tab, i) => {
    tab.classList.toggle('shown', i === index);
    tab.classList.toggle('current', i === current);
  });
}

const AMP_NAMES = {
  off: 'Усилитель выключен',
  softstart: 'Плавный пуск',
  warmup: 'Прогрев ламп',
  ready: 'Усилитель включён',
  cooling: 'Охлаждение'
};

function chip(id, cls, text) {
  $(id).className = 'chip' + (cls ? ' ' + cls : '');
  $(id).textContent = text;
}

// Управление заблокировано, пока усилитель не готов (плавный пуск, прогрев, охлаждение)
function locked() {
  return state && state.amp !== 'ready' && state.amp !== 'off';
}

// Выбор частоты и ручная перестройка - только при включённом и прогретом усилителе
function canTune() {
  return state && state.amp === 'ready';
}

function mmss(until) {
  const left = Math.max(0, Math.ceil((until - Date.now()) / 1000));
  return Math.floor(left / 60) + ':' + String(left % 60).padStart(2, '0');
}

function showAmpState() {
  if (!state) return;
  let text = AMP_NAMES[state.amp] || state.amp;
  if (locked()) text += ': ' + mmss(remainUntil);
  $('ampstate').textContent = text;
  showAmpNote();
}

function showAmpNote() {
  const s = state;
  let note = '';
  if (s.ampStartPending) note = 'Ищется и подтверждается положение 1 БМЗ перед включением усилителя.';
  else if (locked()) note = 'Управление заблокировано (' + (AMP_NAMES[state.amp] || '') + ').';
  else if (s.amp === 'off') note = 'Выбор частоты и настройка доступны после включения усилителя.';
  $('ampnote').textContent = note;
}

// Индикатор привода КПЕ или вариометра: положение, перестройка, не встал, нет связи
function servoChipClass(position, moving, failed) {
  return position < 0 || failed ? 'bad' : moving ? 'wait' : 'on';
}

function servoChipText(position, moving, failed) {
  return position < 0 ? 'нет связи' : moving ? 'перестройка' : failed ? 'не встал' : position;
}

function showAmp(s) {
  remainUntil = Date.now() + s.remain * 1000;
  $('power').hidden = s.amp === 'cooling';
  chip('c-power', s.power ? 'on' : '', 'Питание: ' + (s.power ? 'вкл' : 'выкл'));
  chip('c-soft', s.soft ? 'on' : '', 'Плавный пуск: ' + (s.soft ? 'готов' : 'идёт'));
  chip('c-psu', s.anodePsu ? 'on' : '', 'Анодный БП: ' + (s.anodePsu ? 'вкл' : 'выкл'));
  chip('c-anode', s.anode ? 'on' : '', 'Анодное 3000 В: ' + (s.anode ? 'вкл' : 'выкл'));
  chip('c-lf', s.lf ? 'on' : '', 'Подстёжка НЧ: ' + (s.lf ? 'вкл' : 'выкл'));
  chip('c-ptt', s.pttOutput ? 'on' : '', 'Реле PTT: ' + (s.pttOutput ? 'вкл' : 'выкл'));
  chip('c-prot', s.protectLatched || s.protect ? 'bad' : 'on', 'Защита: ' + (s.protectLatched ? 'сработала' : s.protect ? 'сигнал' : 'норма'));
  $('txallow').className = s.pttAllowed ? 'ok' : '';
  $('txallow').textContent = s.pttAllowed ? 'PTT разрешён' : 'PTT запрещён: ' + s.pttReason;
  chip('c-cap', servoChipClass(s.servoCap, s.capMoving, s.capFailed), 'КПЕ: ' + servoChipText(s.servoCap, s.capMoving, s.capFailed));
  let swText, swClass;
  if (s.swHomeSearch) {
    swText = s.swHomeChecking ? 'проверка геркона на 0°…' : 'поиск геркона шагами по 180°…';
    swClass = 'wait';
  } else if (s.swHomeFailed) {
    swText = s.swError || 'поиск геркона завершился ошибкой';
    swClass = 'bad';
  } else if (s.servoSwitch < 0) {
    swText = 'нет связи';
    swClass = 'bad';
  } else if (s.swZero === false) {
    swText = s.swError || 'положение не подтверждено — запустите поиск геркона';
    swClass = 'bad';
  } else if (s.swMoving) {
    swText = 'поворот';
    swClass = 'wait';
  } else if (s.swQueue > 0) {
    swText = 'в очереди: ' + s.swQueue;
    swClass = 'wait';
  } else if (s.swFailed) {
    swText = s.swError || 'не встал';
    swClass = 'bad';
  } else {
    swText = 'полож. ' + (s.sw || '-');
    swClass = 'on';
  }
  chip('c-switch', swClass, 'Переключатель: ' + swText);
  $('swpos').textContent = s.servoSwitch < 0 ? 'нет связи' : withDegrees(s.servoSwitch);
  $('swhomestatus').textContent = s.servoSwitch < 0
    ? 'Геркон: нет связи с приводом'
    : !s.swHomeSampleKnown ? 'Геркон: ещё не проверялся на 0°'
    : 'Последняя проверка геркона: ' + (s.swHome ? 'активен' : 'не активен');
  $('switchstate').textContent = s.swHomeSearch
    ? (s.swHomeChecking ? 'Проверка геркона при остановке на 0°.' : 'Поиск в одном направлении; пройдено шагов: ' + s.swHomeSteps + '.')
    : s.swQueue > 0 ? 'Ожидающих команд: ' + s.swQueue + '.'
    : s.swError ? 'Ошибка: ' + s.swError
    : s.swZero ? 'Положение подтверждено.' : 'Положение не подтверждено.';
  chip('c-vario', servoChipClass(s.servoVario, s.varioMoving, s.varioFailed),
    'Вариометр: ' + servoChipText(s.servoVario, s.varioMoving, s.varioFailed));
  $('power').textContent = s.ampStartPending ? 'Поиск положения 1…' : s.amp === 'off' ? 'Включить' : 'Выключить';
  $('power').className = s.amp === 'off' ? 'off' : 'on';
  $('power').disabled = !!s.ampStartPending;
  $('resetprot').hidden = !s.protectLatched;
  $('version').hidden = s.api === API_VERSION;
  showAmpState();
}

// Отключает ручки внутри блока панели настройки; включать обратно не нужно -
// showState каждый раз сначала выставляет все ручки панели заново
function freeze(box, off) {
  if (!off) return;
  for (const el of box.querySelectorAll('button, input')) el.disabled = true;
}

const SENSOR_STATUS = {
  not_configured: "не настроен", connecting: "подключение", ok: "связь есть",
  i2c_nack: "нет ответа I²C", i2c_timeout: "тайм-аут I²C", i2c_error: "ошибка I²C",
  i2c_short_read: "неполный ответ I²C", bus_init_error: "ошибка шины",
  wrong_device: "неверная микросхема", config_mismatch: "ошибка настройки",
  out_of_range: "измерение вне диапазона"
};

function showMeasurements(m) {
  const known = m && m.configured;
  const number = function (value, places) {
    return typeof value === "number" && Number.isFinite(value) ? value.toFixed(places) : "—";
  };
  $("measure-anode").textContent = number(m && m.anodeMa, 1);
  $("measure-grid").textContent = number(m && m.gridMa, 3);
  $("measure-screen").textContent = number(m && m.screenMa, 1);
  $("measure-power").textContent = number(m && m.powerUa, 1);
  const status = known && m.ina226 === "ok" && m.ina3221 === "ok";
  $("measurement-state").textContent = !known ? "Датчики не настроены" : status ? "Датчики отвечают" : "Ошибка датчика";
  $("measurement-ina226").textContent = "INA226: " + (m ? SENSOR_STATUS[m.ina226] || m.ina226 : "нет данных");
  $("measurement-ina3221").textContent = "INA3221: " + (m ? SENSOR_STATUS[m.ina3221] || m.ina3221 : "нет данных");
  const causes = m ? m.criticalCauses : 0;
  const messages = [];
  if (causes & 0x200) messages.push("анод");
  if (causes & 0x100) messages.push("вторая сетка");
  if (causes & 0x80) messages.push("канал мощности");
  if (m && m.criticalUnknown) messages.push("причина не определена");
  $("measurement-protection").textContent = state && state.protectLatched ? "Защита сработала" :
    !m || !m.anodeLimitSet ? "Порог INA3221 не настроен" :
    m.screenLimitSet ? "Пороги INA3221 заданы" : "Порог второй сетки не задан";
  $("measurement-reason").textContent = messages.length ? "Причина: " + messages.join(", ") :
    "Линия CRITICAL и внешняя защёлка не проверены";
  $("measurement-reset").disabled = !state || !state.protectLatched;
  const calRunning = m && m.calibrationState >= 1 && m.calibrationState <= 3;
  $("screen-calibration-start").disabled = !m || calRunning || (m.calibrationFault && !m.calibrationRetry);
  $("screen-calibration-cancel").disabled = !calRunning;
  $("screen-calibration-recover").hidden = !m || m.calibrationRecovery === null;
  const calStates = ["Калибровка не запущена", "Установление режима", "Измерение", "Отключение PTT", "Калибровка завершена", "Ошибка калибровки"];
  $("screen-calibration-status").textContent = !m ? "Нет данных" : m.calibrationFault ? (m.calibrationRetry ? "Повторите первую калибровку; передача заблокирована" : "Ошибка сохранения или защиты; передача заблокирована") : (calStates[m.calibrationState] || "Нет данных");
  $("measurement-save").disabled = !m || measurementSaving || calRunning;
  if (m && !measurementDirty && !measurementSaving) {
    $("offset-anode").value = m.anodeOffset;
    $("offset-screen").value = m.screenOffset;
    $("offset-grid").value = m.gridOffset;
    $("offset-power").value = m.powerOffset;
    $("screen-idle").value = m.screenIdle === null ? "" : m.screenIdle;
    $("measurement-calibration-state").textContent = m.screenCalibrated ? "Холостой ток задан" : "Холостой ток не задан";
  }
}

function measurementFormChanged() { measurementDirty = true; }
async function saveMeasurements(event) {
  event.preventDefault();
  if (measurementSaving) return;
  measurementSaving = true;
  $("measurement-save").disabled = true;
  $("measurement-calibration-state").textContent = "Сохранение...";
  const data = new URLSearchParams();
  data.set("anode", $("offset-anode").value);
  data.set("screen", $("offset-screen").value);
  data.set("grid", $("offset-grid").value);
  data.set("power", $("offset-power").value);
  data.set("idle", $("screen-idle").value);
  try {
    const result = await post("/api/measurements/calibration?" + data.toString());
    measurementDirty = false;
    measurementSaving = false;
    showState(result);
    $("measurement-calibration-state").textContent = "Сохранено; пороги настраиваются";
  } catch (error) {
    $("measurement-calibration-state").textContent = error instanceof TypeError ? "Нет связи с контроллером" : error.message;
  } finally {
    measurementSaving = false;
    $("measurement-save").disabled = !state || !state.measurements;
  }
}
function startScreenCalibration() {
  if (!$("screen-calibration-no-rf").checked) {
    $("screen-calibration-status").textContent = "Подтвердите отсутствие входного ВЧ-сигнала";
    return;
  }
  command("/api/measurements/screen-calibration?action=start&noRf=1");
}
function recoverScreenCalibration() {
  const value = state && state.measurements && state.measurements.calibrationRecovery;
  if (value === null || value === undefined) return;
  if (confirm("Выключите усилитель. Проверить сохранённый ток " + value + " мА и восстановить его для защиты?"))
    command("/api/measurements/screen-calibration?action=recover&confirm=1");
}
$("screen-calibration-recover").addEventListener("click", recoverScreenCalibration);
function cancelScreenCalibration() { command("/api/measurements/screen-calibration?action=cancel"); }
$("screen-calibration-start").addEventListener("click", startScreenCalibration);
$("screen-calibration-cancel").addEventListener("click", cancelScreenCalibration);
function resetMeasurementProtection() { command("/api/protection/reset"); }
$("measurement-form").addEventListener("input", measurementFormChanged);
$("measurement-form").addEventListener("submit", saveMeasurements);
$("measurement-reset").addEventListener("click", resetMeasurementProtection);

function showState(s) {
  // при смене частоты переходим на её диапазон
  const freqChanged = !state || state.freq !== s.freq;
  if (freqChanged) {
    dirty = false;
    lastInput = 0;
  }
  state = s;
  showAmp(s);
  showTci(s);
  showLogging(s);
  showControl(s);
  showMeasurements(s.measurements);
  showBand(freqChanged && s.freq in bandOf ? bandOf[s.freq] : shownBand);
  $('freq').textContent = s.freq || '-';
  $('cap').textContent = pos(s.cap);
  $('vario').textContent = pos(s.vario);
  $('sw').textContent = s.sw || '-';
  $('swlabel').textContent = s.sw || 'не выбрано';
  if (!switchButtons.length) {
    for (let n = 1; n <= s.swmax; n++) {
      const b = document.createElement('button');
      b.textContent = n;
      b.onclick = () => command('/api/move?freq=' + state.freq + '&sw=' + n);
      $('switch').appendChild(b);
      switchButtons.push(b);
    }
  }
  switchButtons.forEach((b, i) => b.classList.toggle('active', i + 1 === s.sw));
  for (const f in buttons) {
    buttons[f].classList.toggle('active', Number(f) === s.freq);
    buttons[f].disabled = !canSelectCell();
    buttons[f].classList.toggle('requested', s.control === 'auto' &&
      Number(f) === (s.radioPending || s.autoTarget) && Number(f) !== s.freq);
  }
  if (s.freq && buttons[s.freq]) buttons[s.freq].classList.toggle('saved', s.saved);
  $('error').textContent = '';

  $('tuning').checked = s.tuning;
  $('panel').hidden = !s.tuning;
  $('files').hidden = !s.tuning;
  const ready = s.freq > 0;
  $('hint').textContent = ready ? 'Настройка для частоты ' + s.freq + ' кГц' : 'Выберите частоту в таблице';
  for (const el of $('panel').querySelectorAll('button, input')) el.disabled = !ready || !canEditCell();
  // без связи с приводом его ручки неактивны
  freeze(servoBoxes.cap, s.servoCap < 0);
  freeze(servoBoxes.vario, s.servoVario < 0);
  freeze($('switch'), s.servoSwitch < 0);
  const switchControlLocked = !['off', 'ready'].includes(s.amp) ||
    (s.control === 'auto' && !canEditCell());
  for (const el of $('swcalib').querySelectorAll('button, input'))
    el.disabled = s.servoSwitch < 0 || switchControlLocked;
  $('save').disabled = !ready || !canEditCell() || (!s.sw && s.servoSwitch >= 0);
  $('reset').disabled = !ready || !canEditCell() || !s.saved;
  $('lf').checked = !!s.lf;
  const changed = ready && (s.cap !== s.pcap || s.vario !== s.pvario || s.sw !== s.psw ||
    (s.lf ? 1 : 0) !== (s.plf || 0));
  $('unsaved').textContent = !ready ? '' : !s.saved ? 'точка не настроена' : changed ? 'положение не сохранено' : 'сохранено';

  // пока пользователь крутит ручки, не перебиваем их значениями с контроллера
  if (ready && !dirty && !sending && Date.now() - lastInput > 1500) {
    target.cap = s.cap;
    target.vario = s.vario;
    showTarget();
  }
}

function flush() {
  if (sending || !dirty) return;
  sending = true;
  dirty = false;
  post('/api/move?freq=' + targetFrequency + '&cap=' + target.cap + '&vario=' + target.vario).then(s => {
    sending = false;
    if (dirty) flush(); else showState(s);
  }).catch(e => {
    sending = false;
    showError(e);
  });
}

function setTarget(name, value) {
  if (!state || !canEditCell()) return;
  targetFrequency = state.freq;
  target[name] = Math.max(0, Math.min(MAX_FOR[name], Math.round(value)));
  lastInput = Date.now();
  dirty = true;
  showTarget();
  flush();
}

function command(url) {
  lastInput = 0;
  post(url).then(showState).catch(showError);
}

// Колесо мыши над ползунком двигает его: 10 шагов за щелчок, с Shift - 1 шаг.
// Значение меняется так же, как при перетаскивании (событие input)
const WHEEL_STEP = 10;
function addWheel(slider) {
  slider.addEventListener('wheel', e => {
    if (slider.disabled) return;
    e.preventDefault();
    const delta = e.deltaY || e.deltaX;  // с Shift браузер отдаёт прокрутку в deltaX
    if (!delta) return;
    const step = (e.shiftKey ? 1 : WHEEL_STEP) * (delta > 0 ? -1 : 1);
    slider.value = Math.max(Number(slider.min), Math.min(Number(slider.max), Number(slider.value) + step));
    slider.dispatchEvent(new Event('input'));
  }, {passive: false});
}

function refresh() {
  fetch('/api/state').then(r => r.json()).then(showState).catch(showError);
}

for (const [name, title] of SERVOS) {
  const box = document.createElement('div');
  box.className = 'servo';
  const head = document.createElement('div');
  head.className = 'title';
  head.append(title + ': ');
  labels[name] = document.createElement('b');
  head.appendChild(labels[name]);
  const slider = document.createElement('input');
  slider.type = 'range';
  slider.min = 0;
  slider.max = MAX_FOR[name];
  slider.oninput = () => setTarget(name, Number(slider.value));
  sliders[name] = slider;
  addWheel(slider);
  const steps = document.createElement('div');
  steps.className = 'steps';
  for (const step of STEPS) {
    const b = document.createElement('button');
    b.textContent = (step > 0 ? '+' : '') + step;
    b.onclick = () => setTarget(name, target[name] + step);
    steps.appendChild(b);
  }
  box.append(head, slider, steps);
  servoBoxes[name] = box;
  $('servos').appendChild(box);
}

$('power').onclick = () => {
  const on = state.amp === 'off';
  if (!confirm(on ? 'Включить усилитель?' : 'Выключить усилитель? Усилитель перейдёт в охлаждение.')) return;
  post('/api/power?on=' + (on ? 1 : 0)).then(showState).catch(showError);
};
$('resetprot').onclick = () => command('/api/protection/reset');
setInterval(showAmpState, 1000);

$('tuning').onchange = () => command('/api/mode?tuning=' + ($('tuning').checked ? 1 : 0));
$('lf').onchange = () => command('/api/move?freq=' + state.freq + '&lf=' + ($('lf').checked ? 1 : 0));
$('save').onclick = () => command('/api/save?freq=' + state.freq);
$('reset').onclick = () => {
  if (confirm('Сбросить сохранённую настройку для ' + state.freq + ' кГц?')) command('/api/reset?freq=' + state.freq);
};

const SERVO_NAMES = {1: 'КПЕ', 2: 'вариометр', 3: 'переключатель БМЗ'};

$('swzero').onclick = () => {
  post('/api/switch/zero').then(s => {
    showState(s);
    serviceMessage('Команда поставлена в очередь: серво повернётся в выбранном направлении к следующему 0°.');
  }).catch(serviceError);
};

$('swhome').onclick = () => {
  post('/api/switch/home').then(s => {
    showState(s);
    serviceMessage('Однонаправленный поиск геркона поставлен в очередь.');
  }).catch(serviceError);
};

$('swnext').onclick = () => {
  post('/api/switch/jog?dir=next').then(s => {
    showState(s);
    serviceMessage('Команда «следующее положение» поставлена в очередь.');
  }).catch(serviceError);
};

$('swprev').onclick = () => {
  post('/api/switch/jog?dir=prev').then(s => {
    showState(s);
    serviceMessage('Команда «предыдущее положение» поставлена в очередь.');
  }).catch(serviceError);
};

function serviceMessage(text) {
  $('servicemsg').textContent = text;
}

function serviceError(e) {
  serviceMessage(e instanceof TypeError ? 'нет связи с контроллером' : e.message);
}

$('scan').onclick = () => {
  serviceMessage('Поиск приводов...');
  post('/api/servo/scan').then(r => {
    if (!r.servos.length) {
      serviceMessage('Приводы не найдены: проверьте питание и подключение шины.');
      return;
    }
    serviceMessage(r.servos.map(s => 'ID ' + s.id + (SERVO_NAMES[s.id] ? ' (' + SERVO_NAMES[s.id] + ')' : '') +
      ': положение ' + (s.pos < 0 ? 'не прочитано' : s.pos)).join('\n'));
  }).catch(serviceError);
};

$('setid').onclick = () => {
  const from = $('idfrom').value, to = $('idto').value;
  if (!confirm('Сменить ID привода ' + from + ' на ' + to + '? На шине должен быть только этот привод.')) return;
  post('/api/servo/id?from=' + from + '&to=' + to)
    .then(r => serviceMessage('Готово: привод отвечает на ID ' + r.id + '.')).catch(serviceError);
};

$('wwwupload').onclick = () => {
  const files = $('wwwfiles').files;
  if (!files.length) return;
  const form = new FormData();
  for (const f of files) form.append('file', f, f.name);
  serviceMessage('Загрузка файлов...');
  fetch('/api/www', {method: 'POST', body: form}).then(r => r.json().then(j => {
    if (!r.ok) throw new Error(j.error || ('ошибка ' + r.status));
    serviceMessage('Загружено файлов: ' + j.files + '. Страница перезагрузится.');
    setTimeout(() => location.reload(), 1000);
  })).catch(serviceError);
};

$('export').onclick = () => location.href = '/api/points.csv';
$('import').onclick = () => $('importfile').click();
$('importfile').onchange = () => {
  const file = $('importfile').files[0];
  $('importfile').value = '';
  if (!file || !confirm('Заменить все сохранённые настройки содержимым файла ' + file.name + '?')) return;
  file.text().then(text => fetch('/api/points.csv', {method: 'POST', headers: {'Content-Type': 'text/plain'}, body: text}))
    .then(r => r.json().then(j => {
      if (!r.ok) throw new Error(j.error || ('ошибка ' + r.status));
      alert('Загружено точек: ' + j.loaded);
      location.reload();
    })).catch(showError);
};

fetch('/api/table').then(r => r.json()).then(bands => {
  bands.forEach((band, index) => {
    const tab = document.createElement('button');
    tab.textContent = band.name;
    tab.onclick = () => showBand(index);
    $('bands').appendChild(tab);
    bandTabs.push(tab);
    const box = document.createElement('div');
    box.className = 'band';
    for (const [freq, cap, vario, saved] of band.points) {
      const b = document.createElement('button');
      b.textContent = freq;
      b.classList.toggle('saved', !!saved);
      b.onclick = () => command('/api/select?freq=' + freq);
      box.appendChild(b);
      buttons[freq] = b;
      bandOf[freq] = index;
    }
    $('table').appendChild(box);
    bandBoxes.push(box);
  });
  showBand(0);
  refresh();
  setInterval(refresh, 1000);
}).catch(showError);
