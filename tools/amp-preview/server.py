"""Локальный макет Р-140. Все значения вымышленные, состояние живёт до перезапуска."""

import ipaddress
import json
import math
import os
import tempfile
import time
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Event, Lock, RLock, Thread
from urllib.parse import parse_qs, urlsplit


ROOT = Path(__file__).resolve().parent
FILES = {
    "/index.html": "text/html",
    "/style.css": "text/css",
    "/app.js": "text/javascript",
}
INTERVAL = 240
CALIBRATION_FILE = Path("/srv/remote-build/tmp/amp-preview-ig2.json")
IG2_THRESHOLD_MA = 70.0


class Blocked(Exception):
    """Команда недоступна в текущем состоянии."""


def number(params, key, low, high):
    value = params.get(key, "")
    if not value.isascii() or not value.isdecimal() or len(value) > 8:
        raise ValueError
    result = int(value)
    if not low <= result <= high:
        raise ValueError
    return result


def preset(freq):
    return {
        "cap": 1200 + freq % 1700,
        "vario": 3000 - freq % 1600,
        "sw": 1 + sum(freq >= limit for limit in (3000, 6000, 11000, 18000)),
        "lf": freq < 3000,
    }


class Amplifier:
    def __init__(self):
        self.logs = deque(maxlen=80)
        self.freq = 14175
        self.saved = {f: preset(f) for f in (1850, 3650, 7100, 14000, 14175, 14200, 21200, 28500)}
        self.tuning = self.saved[self.freq].copy()
        self.offset = 0
        self.amp = "ready"
        self.deadline = 0
        self.cool_until = 0
        self.tx = False
        self.latched = False
        self.cause = False
        self.ig2_fault = False
        self.control = "manual"
        self.tuning_enabled = False
        self.tci_host = ""
        self.tci_port = 50001
        self.tci_enabled = False
        self.tci_link = False
        self.tci_running = None
        self.tci_frequency = None
        self.tci_modulation = None
        self.tci_fresh = False
        self.lock = RLock()
        self.ig2_calibrated = False
        self.ig2_idle_ma = None
        self.ig2_active = False
        self.ig2_phase = "not_calibrated"
        self.ig2_error = ""
        self.ig2_started = 0.0
        self.ig2_phase_started = 0.0
        self.ig2_raw_ma = 30.0
        self.ig2_relay8_request = False
        self.ig2_generation = 0
        self.ig2_cancel_event = None
        self.ig2_thread = None
        self.load_ig2_calibration()
        self.log("Имитатор запущен. Усилитель готов")

    def log(self, message):
        self.logs.appendleft(time.strftime("%H:%M:%S  ") + message)

    def load_ig2_calibration(self):
        try:
            data = json.loads(CALIBRATION_FILE.read_text(encoding="utf-8"))
            idle = float(data.get("idleMa"))
            if not math.isfinite(idle) or not 0 <= idle <= 1000:
                return
            self.ig2_idle_ma = idle
            self.ig2_calibrated = True
            self.ig2_phase = "saved"
        except (OSError, ValueError, TypeError, AttributeError):
            return

    def save_ig2_calibration(self, idle_ma):
        CALIBRATION_FILE.parent.mkdir(parents=True, exist_ok=True)
        fd, temp_path = tempfile.mkstemp(prefix="amp-preview-ig2-", suffix=".tmp", dir=str(CALIBRATION_FILE.parent))
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as stream:
                json.dump({"idleMa": idle_ma, "savedAt": time.time()}, stream)
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temp_path, CALIBRATION_FILE)
        finally:
            try:
                os.unlink(temp_path)
            except FileNotFoundError:
                pass

    def ig2_sample(self, now):
        value = 30.0 + 0.35 * math.sin(now * 7.1) + 0.2 * math.sin(now * 3.7)
        if self.tx and not self.ig2_active:
            value += 37.0 + 0.6 * math.sin(now * 5.3)
        return value

    def start_ig2_calibration(self, now):
        if self.ig2_active:
            raise Blocked("Калибровка уже выполняется")
        self.require_ready()
        if self.tx:
            raise Blocked("Сначала завершите TX")
        if self.control == "auto" and (
            not self.tci_enabled or not self.tci_link or
            not self.tci_running or not self.tci_fresh
        ):
            raise Blocked("Для калибровки отключите Авто TCI или восстановите связь")
        if self.power_value(now) != 0:
            raise Blocked("Для калибровки нужна нулевая выходная мощность")
        self.ig2_generation += 1
        generation = self.ig2_generation
        cancel_event = Event()
        self.ig2_cancel_event = cancel_event
        self.ig2_active = True
        self.ig2_phase = "establishing"
        self.ig2_error = ""
        self.ig2_started = time.monotonic()
        self.ig2_phase_started = self.ig2_started
        self.ig2_relay8_request = True
        self.tx = True
        self.ig2_raw_ma = self.ig2_sample(now)
        self.ig2_thread = Thread(
            target=self.run_ig2_calibration,
            args=(generation, cancel_event),
            daemon=True,
        )
        self.ig2_thread.start()
        self.log("Начата калибровка IG2: реле 8, цепь 6/7, Pout=0")

    def abort_ig2_calibration(self, reason, now, phase="error"):
        if not self.ig2_active:
            return
        self.ig2_active = False
        self.ig2_generation += 1
        if self.ig2_cancel_event is not None:
            self.ig2_cancel_event.set()
        self.ig2_relay8_request = False
        self.stop_tx(now)
        self.ig2_phase = phase
        self.ig2_error = reason
        self.log("Калибровка IG2 остановлена: " + reason)

    def run_ig2_calibration(self, generation, cancel_event):
        started = time.monotonic()
        if cancel_event.wait(3.0):
            return
        with self.lock:
            if not self.ig2_active or generation != self.ig2_generation:
                return
            now = self.tick()
            if self.amp != "ready" or self.latched or not self.tx:
                self.abort_ig2_calibration("Усилитель или PTT потерял готовность", now)
                return
            self.ig2_phase = "measuring"
            self.ig2_phase_started = time.monotonic()
            self.log("Измерение тока покоя IG2, PTT включён без ВЧ")

        total = 0.0
        count = 0
        measure_started = time.monotonic()
        while time.monotonic() - measure_started < 1.0:
            with self.lock:
                if not self.ig2_active or generation != self.ig2_generation:
                    return
                now = self.tick()
                if self.amp != "ready" or self.latched:
                    self.abort_ig2_calibration("Усилитель потерял готовность", now)
                    return
                value = self.ig2_sample(now)
                self.ig2_raw_ma = value
            total += value
            count += 1
            cancel_event.wait(0.1)

        with self.lock:
            if not self.ig2_active or generation != self.ig2_generation:
                return
            now = self.tick()
            if time.monotonic() - started > 10.0:
                self.abort_ig2_calibration("Тайм-аут калибровки", now)
                return
            if self.amp != "ready" or self.latched or not self.tx:
                self.abort_ig2_calibration("Условия калибровки изменились", now)
                return
            if count < 8:
                self.abort_ig2_calibration("Недостаточно свежих измерений", now)
                return
            idle_ma = total / count
            if not math.isfinite(idle_ma):
                self.abort_ig2_calibration("Некорректное среднее измерений", now)
                return
            self.ig2_relay8_request = False
            self.stop_tx(now)
            self.ig2_phase = "saving"
            self.ig2_phase_started = time.monotonic()
            try:
                self.save_ig2_calibration(idle_ma)
            except OSError as exc:
                self.abort_ig2_calibration("Не удалось сохранить калибровку: " + str(exc), now)
                return
            self.ig2_idle_ma = idle_ma
            self.ig2_calibrated = True
            self.ig2_active = False
            self.ig2_phase = "complete"
            self.ig2_error = ""
            self.log("Калибровка IG2 завершена: ток покоя %.2f мА" % idle_ma)

    def power_value(self, now):
        if self.ig2_active or not self.tx:
            return 0
        ideal = preset(self.freq)
        loss = sum(((self.tuning[k] - ideal[k]) / 900) ** 2 for k in ("cap", "vario"))
        loss += 2 * (self.tuning["sw"] != ideal["sw"]) + (self.tuning["lf"] != ideal["lf"])
        signal = (1 + 0.018 * math.sin(now * 2)) / (1 + loss)
        return round(1250 * signal)

    def apply_auto_tci_frequency(self, now):
        if self.control != "auto" or not self.tci_enabled or not self.tci_link:
            return
        if not self.tci_running or not self.tci_fresh or self.tci_frequency is None:
            return
        if self.amp != "ready" or self.latched or self.tx or self.ig2_active:
            return
        freq = self.tci_frequency // 1000
        if self.freq == freq:
            return
        self.freq = freq
        self.tuning = self.saved.get(freq, preset(freq)).copy()
        self.log(f"Авто TCI выбрал {freq} кГц")

    def tick(self):
        now = time.monotonic() + self.offset
        if self.amp == "warmup" and now >= self.deadline:
            self.amp = "ready"
            self.log("Прогрев завершён")
        elif self.amp == "cooling" and now >= self.deadline:
            self.amp = "off"
            self.log("Охлаждение завершено. Питание выключено")
        return now

    def require_ready(self):
        if self.latched:
            raise Blocked("Сначала сбросьте защиту")
        if self.amp != "ready":
            raise Blocked("Усилитель не готов")

    def stop_tx(self, now):
        if self.tx:
            self.tx = False
            self.cool_until = now + INTERVAL
            self.log("Передача завершена")

    def power(self, on, now):
        if on:
            if self.amp != "off":
                raise Blocked("Включение доступно после полного выключения")
            self.amp = "warmup"
            self.deadline = now + INTERVAL
            self.log("Начат прогрев")
        elif self.amp not in ("off", "cooling"):
            self.stop_tx(now)
            if self.cool_until > now:
                self.amp = "cooling"
                self.deadline = self.cool_until
                self.log("Начато охлаждение")
            else:
                self.amp = "off"
                self.log("Питание выключено")

    def demo(self, event, now):
        if event == "ig2-trip":
            if not self.tx or not self.ig2_calibrated or self.ig2_active:
                raise Blocked("Для имитации перегрузки IG2 нужна штатная передача")
            self.ig2_fault = True
        elif event == "trip":
            self.ig2_fault = False
            self.abort_ig2_calibration("Сработала защита", now)
            self.stop_tx(now)
            self.cause = self.latched = True
            self.log("Защита по току анода. PTT и анодное отключены")
        elif event == "clear":
            self.ig2_fault = False
            self.cause = False
            self.log("Сигнал перегрузки снят")
        elif event == "tx":
            self.require_ready()
            if self.ig2_active:
                raise Blocked("Штатный TX заблокирован во время калибровки")
            if self.tx:
                self.stop_tx(now)
            else:
                if not self.ig2_calibrated:
                    raise Blocked("Сначала выполните калибровку IG2")
                if self.control == "auto" and (
                    not self.tci_enabled or not self.tci_link or
                    not self.tci_running or not self.tci_fresh
                ):
                    raise Blocked("Авто TCI ожидает активную связь и свежую частоту")
                self.tx = True
                self.log("Передача")
        elif event == "advance":
            self.offset += 60
            self.log("Время модели сдвинуто на минуту")
        elif event in ("warmup", "ready", "cooling", "off"):
            if self.latched:
                raise Blocked("Сначала сбросьте защиту")
            # Независимые исходные сценарии макета, не команды питания.
            self.amp = event
            self.tx = self.cause = self.latched = False
            self.deadline = now + INTERVAL
            self.cool_until = self.deadline if event == "cooling" else 0
            self.log("Загружен демонстрационный сценарий " + event)
        else:
            raise ValueError

    def command(self, path, params):
        with self.lock:
            return self._command(path, params)

    def _command(self, path, params):
        now = self.tick()
        if path == "/api/ig2/calibrate":
            if params.get("confirm") != "1":
                raise ValueError
            self.start_ig2_calibration(now)
        elif path == "/api/ig2/cancel":
            if not self.ig2_active:
                raise Blocked("Калибровка не выполняется")
            self.abort_ig2_calibration("Отменено пользователем", now, "cancelled")
        elif self.ig2_active:
            event = params.get("event") if path == "/api/demo" else None
            turning_off = path == "/api/power" and params.get("on") == "0"
            losing_tci = path == "/api/tci/link" and params.get("up") == "0"
            if event == "trip":
                self.abort_ig2_calibration("Сработала защита", now)
            elif turning_off:
                self.abort_ig2_calibration("Питание выключено", now)
            elif losing_tci:
                self.abort_ig2_calibration("Потеряна связь TCI", now)
            else:
                raise Blocked("Во время калибровки команды заблокированы")
        if path in ("/api/ig2/calibrate", "/api/ig2/cancel"):
            pass
        elif path == "/api/demo":
            self.demo(params.get("event"), now)
        elif path == "/api/power":
            if params.get("on") == "0":
                self.abort_ig2_calibration("Питание выключено", now)
            if "force" in params:
                raise Blocked("Принудительное выключение недоступно")
            self.power(number(params, "on", 0, 1), now)
        elif path == "/api/protection/reset":
            if self.cause:
                raise Blocked("Сигнал перегрузки ещё активен")
            self.latched = False
            self.log("Защита сброшена вручную")
        elif path == "/api/control":
            mode = params.get("mode")
            if mode not in ("manual", "auto"):
                raise ValueError
            self.control = mode
            self.log("Режим управления: " + ("Авто TCI" if mode == "auto" else "Вручную"))
        elif path == "/api/mode":
            value = params.get("tuning")
            if value not in ("0", "1"):
                raise ValueError
            self.tuning_enabled = value == "1"
            self.log("Режим настройки " + ("включён" if self.tuning_enabled else "выключен"))
            self.log("Управление TCI " + ("разрешено" if self.tuning_enabled else "запрещено"))
        elif path == "/api/tci":
            if not self.tuning_enabled:
                raise Blocked("Сначала разрешите управление TCI")
            host = params.get("host", "")
            enabled = params.get("enabled")
            port = number(params, "port", 1, 65535)
            if enabled not in ("0", "1"):
                raise ValueError
            if host:
                try:
                    address = ipaddress.IPv4Address(host)
                except ipaddress.AddressValueError:
                    raise ValueError
                if str(address) != host or not 1 <= int(host.split(".")[0]) <= 223:
                    raise ValueError
            elif enabled == "1":
                raise ValueError
            next_enabled = enabled == "1"
            changed = host != self.tci_host or port != self.tci_port or next_enabled != self.tci_enabled
            if changed:
                self.tci_host = host
                self.tci_port = port
                self.tci_enabled = next_enabled
                self.tci_link = False
                self.tci_running = None
                self.tci_frequency = None
                self.tci_modulation = None
                self.tci_fresh = False
                self.log("Настройки ExpertSDR сохранены; переподключение")
            else:
                self.log("Настройки ExpertSDR не изменились")
        elif path == "/api/tci/link":
            value = params.get("up")
            if value not in ("0", "1"):
                raise ValueError
            if value == "1" and not self.tci_enabled:
                raise Blocked("ExpertSDR отключён в настройках")
            already_connected = self.tci_link and self.tci_running
            self.tci_link = value == "1"
            self.tci_running = self.tci_link
            if not self.tci_link:
                self.tci_fresh = False
                if self.control == "auto":
                    self.stop_tx(now)
                self.tci_frequency = None
                self.tci_modulation = None
            elif not already_connected:
                self.tci_fresh = False
            self.log("Связь ExpertSDR " + ("восстановлена" if self.tci_link else "потеряна"))
        elif path == "/api/tci/frequency":
            if not self.tci_enabled or not self.tci_link or not self.tci_running:
                raise Blocked("Нет активной связи ExpertSDR")
            hz = number(params, "freq", 1000000, 30000000)
            if hz % 1000:
                raise ValueError
            self.tci_frequency = hz
            self.tci_fresh = True
            if self.control == "auto" and self.amp == "ready" and not self.latched and not self.tx:
                self.apply_auto_tci_frequency(now)
            self.log(f"Частота TCI: {hz} Гц")
        elif path in ("/api/select", "/api/move", "/api/save", "/api/reset"):
            self.require_ready()
            if path == "/api/select":
                if self.control == "auto":
                    if not self.tuning_enabled or not self.tci_enabled or not self.tci_link or not self.tci_running:
                        raise Blocked("Нет активной связи ExpertSDR")
                    if self.tx:
                        raise Blocked("Настройка TCI заблокирована во время TX")
                self.freq = number(params, "freq", 1000, 30000)
                self.tuning = self.saved.get(self.freq, preset(self.freq)).copy()
                self.log(f"Выбрано {self.freq} кГц")
            elif path == "/api/move":
                values = {}
                for key in ("cap", "vario", "sw"):
                    if key in params:
                        low, high = (1, 5) if key == "sw" else (0, 4095)
                        values[key] = number(params, key, low, high)
                if "lf" in params:
                    if params["lf"] not in ("0", "1", "true", "false"):
                        raise ValueError
                    values["lf"] = params["lf"] in ("1", "true")
                if not values:
                    raise ValueError
                self.tuning.update(values)
            elif path == "/api/save":
                self.saved[self.freq] = self.tuning.copy()
                self.log(f"Сохранена настройка {self.freq} кГц")
            else:
                self.saved.pop(self.freq, None)
                self.tuning = preset(self.freq)
                self.log(f"Сброшена настройка {self.freq} кГц")
        else:
            raise KeyError

    def state(self):
        with self.lock:
            return self._state()

    def _state(self):
        now = self.tick()
        self.apply_auto_tci_frequency(now)
        raw_ig2 = self.ig2_sample(now) if not self.ig2_active else self.ig2_raw_ma
        if self.ig2_fault:
            raw_ig2 = self.ig2_idle_ma + IG2_THRESHOLD_MA + 1
        if self.ig2_calibrated and not self.ig2_active and raw_ig2 >= self.ig2_idle_ma + IG2_THRESHOLD_MA:
            if not self.cause:
                self.log("Защита по току второй сетки. Передача прекращена")
            self.ig2_fault = self.cause = self.latched = True
            self.stop_tx(now)
        ready = self.amp == "ready" and not self.latched
        remaining = 0
        if self.amp in ("cooling", "warmup"):
            remaining = math.ceil(self.deadline - now)
        # Визуальная реакция шкал на регулировку, без физической модели лампы.
        ideal = preset(self.freq)
        loss = sum(((self.tuning[k] - ideal[k]) / 900) ** 2 for k in ("cap", "vario"))
        loss += 2 * (self.tuning["sw"] != ideal["sw"]) + (self.tuning["lf"] != ideal["lf"])
        signal = (1 + 0.018 * math.sin(now * 2)) / (1 + loss) if self.tx and not self.ig2_active else 0
        if not self.ig2_active:
            self.ig2_raw_ma = raw_ig2
        corrected_ig2 = max(0.0, raw_ig2 - self.ig2_idle_ma) if self.ig2_calibrated else None
        tx_allowed = ready and self.ig2_calibrated and not self.ig2_active
        if self.control == "auto":
            tx_allowed = tx_allowed and self.tci_enabled and self.tci_link and self.tci_running and self.tci_fresh
        if self.ig2_active:
            elapsed = max(0.0, time.monotonic() - self.ig2_started)
            progress = min(99, int(100 * elapsed / 4.0))
            ig2_remaining = max(0, math.ceil(4.0 - elapsed))
        else:
            progress = 100 if self.ig2_calibrated else 0
            ig2_remaining = 0
        phase_labels = {
            "not_calibrated": "Требуется калибровка",
            "saved": "Калибровка загружена",
            "establishing": "Установление измерительной цепи",
            "measuring": "Измерение тока покоя",
            "saving": "Сохранение результата",
            "complete": "Калибровка завершена",
            "cancelled": "Калибровка отменена",
            "error": "Ошибка калибровки",
        }
        ig2 = {
            "calibrated": self.ig2_calibrated,
            "idleMa": round(self.ig2_idle_ma, 2) if self.ig2_idle_ma is not None else None,
            "rawMa": round(raw_ig2, 2),
            "correctedMa": round(corrected_ig2, 2) if corrected_ig2 is not None else None,
            "thresholdMa": IG2_THRESHOLD_MA,
            "rawThresholdMa": round(self.ig2_idle_ma + IG2_THRESHOLD_MA, 2) if self.ig2_calibrated else None,
            "fault": self.ig2_fault,
            "thresholdExceeded": corrected_ig2 is not None and corrected_ig2 >= IG2_THRESHOLD_MA,
            "phase": self.ig2_phase,
            "status": self.ig2_error or phase_labels.get(self.ig2_phase, self.ig2_phase),
            "active": self.ig2_active,
            "progress": progress,
            "remaining": ig2_remaining,
            "relay8Request": self.ig2_relay8_request,
            "relayPath": "6/7" if self.ig2_relay8_request else "",
            "error": self.ig2_error,
            "txAllowed": tx_allowed,
        }
        return {
            "amp": self.amp, "remaining": remaining, "tx": self.tx,
            "protectLatched": self.latched, "causeActive": self.cause,
            "pttAllowed": tx_allowed, "txAllowed": tx_allowed, "hv": ready, "freq": self.freq, **self.tuning,
            "anode": round(52 + 610 * signal + 2 * math.sin(now)) if ready else 0,
            "screen": corrected_ig2,
            "grid": round(-0.35 * signal, 2),
            "power": self.power_value(now),
            "ig2": ig2,
            "logs": list(self.logs), "saved": sorted(self.saved),
            "control": self.control, "tuningEnabled": self.tuning_enabled,
            "tci": {"host": self.tci_host, "port": self.tci_port,
                    "enabled": self.tci_enabled, "link": self.tci_link,
                    "running": self.tci_running, "frequency": self.tci_frequency,
                    "modulation": self.tci_modulation, "fresh": self.tci_fresh},
        }


class Handler(BaseHTTPRequestHandler):
    model = Amplifier()
    lock = Lock()

    def reply(self, status, mime, data):
        self.send_response(status)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        path = self.path.partition("?")[0]
        if path == "/api/state":
            self.api()
            return
        if path == "/":
            path = "/index.html"
        if path not in FILES:
            self.send_error(404)
            return
        try:
            data = (ROOT / path[1:]).read_bytes()
        except OSError:
            self.send_error(404)
            return
        self.reply(200, FILES[path], data)

    def do_POST(self):
        self.api()

    def api(self):
        status, error = 200, None
        with self.lock:
            if self.command == "POST":
                try:
                    url = urlsplit(self.path)
                    values = parse_qs(url.query, keep_blank_values=True, max_num_fields=16)
                    params = {key: parts[0] for key, parts in values.items()}
                    self.model.command(url.path, params)
                except ValueError:
                    status, error = 400, "Проверьте параметры команды"
                except KeyError:
                    status, error = 404, "Неизвестная команда"
                except Blocked as exc:
                    status, error = 409, str(exc)
            state = self.model.state()
        if error:
            state["error"] = error
        self.reply(status, "application/json", json.dumps(state, ensure_ascii=False).encode())


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 8765), Handler) as server:
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
