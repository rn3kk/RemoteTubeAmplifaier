"""Serve the ESP32 web assets with a simulated API on port 8767. No hardware access."""
import json
import math
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit, parse_qs
from threading import RLock
ROOT = Path(__file__).resolve().parents[2] / 'esp32-backend' / 'data'
BANDS = [('190m', 1600, 1775), ('160m', 1800, 2000), ('100m', 2900, 3200), ('80m', 3500, 3800), ('40m', 7000, 7200), ('30m', 10100, 10150), ('20m', 14000, 14350), ('17m', 18075, 18175), ('15m', 21000, 21450), ('12m', 24900, 25000), ('10m', 28000, 29700)]

# Each frequency stores [cap, vario, switch, saved, lf].
points = {f: [0, 0, 0, 0, 0] for _, a, b in BANDS for f in range(a, b + 1, 25)}
lock = RLock()
m = dict(
    calibrationState=0,
    calibrationError=0,
    calibrationFault=False,
    calibrationRetry=False,
    calibrationRecovery=None,
    configured=True,
    ina226='ok',
    ina3221='ok',
    anodeMa=50.0,
    screenRawMa=30.0,
    screenMa=None,
    gridMa=0.0,
    powerUa=0.0,
    powerScale=None,
    powerW=None,
    screenCalibrated=False,
    anodeLimitSet=True,
    screenLimitSet=False,
    criticalStatus='ok',
    criticalCauses=0,
    criticalUnknown=False,
    anodeOffset=0,
    screenOffset=0,
    gridOffset=0,
    powerOffset=0,
    screenIdle=None,
)
s = dict(
    freq=0,
    cap=0,
    vario=0,
    sw=0,
    swmax=5,
    swZero=True,
    swQueue=0,
    swQueueBusy=False,
    swError='',
    tuning=False,
    saved=False,
    pcap=-1,
    pvario=-1,
    psw=0,
    plf=0,
    amp='ready',
    remain=0,
    power=True,
    soft=True,
    ampStartPending=False,
    anodePsu=True,
    anode=True,
    lf=False,
    protect=False,
    protectLatched=False,
    pttAllowed=True,
    pttOutput=False,
    pttReason='',
    servoCap=0,
    servoVario=0,
    servoSwitch=0,
    swMoving=False,
    swFailed=False,
    swHome=True,
    swHomeSearch=False,
    swHomeChecking=False,
    swHomeSampleKnown=True,
    swHomeSteps=0,
    swHomeFailed=False,
    capMoving=False,
    capFailed=False,
    varioMoving=False,
    varioFailed=False,
    api=18,
    logsEnabled=True,
    control='manual',
    radioPending=0,
    radioFailed=False,
    autoTarget=0,
    canSelect=True,
    canEdit=False,
    tci=dict(host='192.168.1.100', port=50001, enabled=False, link='disconnected', running=None, frequency=None, modulation=None),
    measurements=m,
)
logs = ['[preview] Имитация запущена; оборудование не подключено']
deadline = 0

def state():
    global deadline
    if deadline and time.monotonic() >= deadline:
        if s['amp'] == 'warmup':
            s.update(amp='ready', soft=True, anodePsu=True, anode=True)
        elif s['amp'] == 'cooling':
            s.update(amp='off', power=False, soft=False, anodePsu=False, anode=False)
        if m['calibrationState'] in (1, 2, 3):
            m.update(calibrationState=4, screenCalibrated=True, screenIdle=30.0, screenMa=0.0, screenLimitSet=True)
        deadline = 0
    s['remain'] = max(0, math.ceil(deadline - time.monotonic())) if s['amp'] in ('warmup', 'cooling') else 0
    s['canSelect'] = s['amp'] == 'ready' and (s['control'] == 'manual' or (s['tuning'] and s['tci']['link'] == 'connected'))
    s['canEdit'] = s['canSelect'] and s['tuning'] and (s['freq'] > 0)
    s['pttAllowed'] = s['amp'] == 'ready' and (not s['protectLatched'])
    s['pttReason'] = '' if s['pttAllowed'] else 'усилитель не готов'
    p = points.get(s['freq'])
    s.update(saved=bool(p and p[3]), pcap=p[0] if p else -1, pvario=p[1] if p else -1, psw=p[2] if p else 0, plf=p[4] if p else 0)
    return s

class Handler(BaseHTTPRequestHandler):

    def send(self, data, mime='application/json', status=200):
        if mime == 'application/json':
            data = json.dumps(data, ensure_ascii=False).encode()
        elif isinstance(data, str):
            data = data.encode()
        self.send_response(status)
        self.send_header('Content-Type', mime + '; charset=utf-8')
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        path = urlsplit(self.path).path
        with lock:
            if path == '/api/state':
                return self.send(state())
            if path == '/api/table':
                return self.send([dict(name=n, points=[[f, *points[f][:2], points[f][3], points[f][2], points[f][4]] for f in range(a, b + 1, 25)]) for n, a, b in BANDS])
            if path in ('/api/logs', '/api/logs/download'):
                return self.send('\n'.join(logs) + '\n', 'text/plain')
            if path == '/api/points.csv':
                return self.send('freq,cap,vario,sw,lf\n' + ''.join((f'{f},{p[0]},{p[1]},{p[2]},{p[4]}\n' for f, p in points.items() if p[3])), 'text/csv')
            files = {'/': 'index.html', '/index.html': 'index.html', '/app.js': 'app.js', '/style.css': 'style.css'}
            if path in files:
                name = files[path]
                return self.send((ROOT / name).read_bytes(), {'html': 'text/html', 'js': 'text/javascript', 'css': 'text/css'}[name.rsplit('.', 1)[1]])
            self.send({'error': 'Неизвестный адрес'}, status=404)

    def do_POST(self):
        global deadline
        url = urlsplit(self.path)
        p = {k: v[-1] for k, v in parse_qs(url.query).items()}
        length = int(self.headers.get('Content-Length', '0'))
        body = self.rfile.read(length)
        if 'application/x-www-form-urlencoded' in self.headers.get('Content-Type', ''):
            p.update({k: v[-1] for k, v in parse_qs(body.decode()).items()})
        with lock:
            path = url.path
            try:
                if path == '/api/power':
                    on = p.get('on') == '1'
                    s.update(amp='warmup' if on else 'cooling', power=True, anode=False, anodePsu=False)
                    deadline = time.monotonic() + 5
                elif path == '/api/control':
                    s['control'] = p['mode']
                elif path == '/api/mode':
                    s['tuning'] = p.get('tuning') == '1'
                elif path == '/api/select':
                    f = int(p['freq'])
                    point = points[f]
                    s.update(freq=f, cap=point[0], vario=point[1], sw=point[2], lf=bool(point[4]), servoCap=point[0], servoVario=point[1])
                elif path == '/api/move':
                    for k in ('cap', 'vario', 'sw', 'lf'):
                        if k in p:
                            s[k] = bool(int(p[k])) if k == 'lf' else int(p[k])
                    s.update(servoCap=s['cap'], servoVario=s['vario'])
                elif path == '/api/save':
                    points[int(p['freq'])] = [s['cap'], s['vario'], s['sw'], 1, int(s['lf'])]
                elif path == '/api/reset':
                    points[int(p['freq'])] = [0, 0, 0, 0, 0]
                elif path == '/api/tci':
                    s['tci'].update(host=p.get('host', ''), port=int(p.get('port', 50001)), enabled=p.get('enabled') == '1', link='disconnected', running=None, frequency=None, modulation=None)
                elif path == '/api/logs':
                    s['logsEnabled'] = p.get('enabled') == '1'
                elif path == '/api/protection/reset':
                    s.update(protect=False, protectLatched=False)
                elif path == '/api/measurements/calibration':
                    for key in ('anode', 'screen', 'grid', 'power'):
                        if key in p:
                            m[key + 'Offset'] = float(p[key])
                    if p.get('idle'):
                        m.update(screenIdle=float(p['idle']), screenCalibrated=True, screenLimitSet=True)
                elif path == '/api/measurements/power-calibration':
                    m['powerScale'] = float(p['referenceW']) / float(p['referenceUa'])
                    m['powerW'] = m['powerUa'] * m['powerScale']
                elif path == '/api/measurements/screen-calibration':
                    if p.get('action') == 'start':
                        m['calibrationState'] = 1
                        deadline = time.monotonic() + 4
                    elif p.get('action') == 'cancel':
                        m['calibrationState'] = 0
                        deadline = 0
                elif path == '/api/servo/scan':
                    return self.send({'servos': [{'id': 1, 'pos': s['cap']}, {'id': 2, 'pos': s['vario']}, {'id': 3, 'pos': s['servoSwitch']}]})
                elif path == '/api/servo/id':
                    return self.send({'id': int(p['to'])})
                elif path in ('/api/switch/zero', '/api/switch/home', '/api/switch/jog'):
                    s.update(swZero=True, swHome=True, swHomeSampleKnown=True)
                elif path == '/api/www':
                    return self.send({'error': 'Загрузка файлов в имитаторе не поддерживается'}, status=501)
                elif path == '/api/points.csv':
                    return self.send({'error': 'Импорт в имитаторе не поддерживается'}, status=501)
                else:
                    return self.send({'error': 'Команда не поддерживается имитатором'}, status=404)
                logs.append('[preview] ' + path)
                return self.send(state())
            except (KeyError, ValueError, ZeroDivisionError):
                return self.send({'error': 'Некорректные параметры'}, status=400)
if __name__ == '__main__':
    import sys
    if len(sys.argv) > 1:
        snapshot = json.loads(Path(sys.argv[1]).read_text())
        for band in snapshot['table']:
            for f, cap, vario, saved, sw, lf in band['points']:
                points[f] = [cap, vario, sw, saved, lf]
        s.update(snapshot['state'])
        m = s['measurements']
        logs = snapshot['logs']
        if s['remain']:
            deadline = time.monotonic() + s['remain']
    ThreadingHTTPServer(('0.0.0.0', 8767), Handler).serve_forever()
