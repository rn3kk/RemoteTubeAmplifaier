#!/usr/bin/env python3
"""Static QA checks for stage 03 critical protection. No board or timing measurement."""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "esp32-backend/esp32-backend.ino"

def body_for(text, name):
    match = re.search(r"(?m)^\s*(?:IRAM_ATTR\s+)?(?:void|bool|int|uint\w+)\s+(?:IRAM_ATTR\s+)?" +
                      re.escape(name) + r"\s*\([^;]*?\)\s*\{", text)
    if not match:
        return None
    opening = text.find("{", match.start(), match.end())
    depth = 1
    end = opening + 1
    while end < len(text) and depth:
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
        end += 1
    return text[opening + 1:end - 1] if depth == 0 else None

def tests():
    text = SOURCE.read_text(encoding="utf-8") + SOURCE.with_name("StateSnapshot.inc").read_text()
    checks = []
    immediate = re.search(r"gpio_isr_handler_add\s*\(\s*\(gpio_num_t\)\s*INA_CRITICAL_PIN\s*,\s*criticalProtectionISR", text)
    checks.append((bool(immediate), "IO16 registered for immediate protection"))
    checks.append((not re.search(r"INPUT_PROTECTION_PIN|externalProtectionISR|protectionInput|GPIO_NUM_43|(?:PIN\s*=\s*|pinMode\()43\b", text),
                   "GPIO43 has no assignment or external protection handler"))
    checks.append((r'\"protect\":false' in text, "API 18 keeps inactive legacy input"))
    isr_names = re.findall(
        r"(?m)^\s*void\s+IRAM_ATTR\s+(\w*(?:ISR|Isr|Interrupt|interrupt)\w*)\s*\([^;]*?\)\s*\{",
        text)
    checks.append((bool(isr_names), "critical input has IRAM interrupt handlers"))
    forbidden = re.compile(
        r"\b(?:Wire\s*\.|measurements\s*\.|appLog\w*\s*\(|Serial\w*\s*\.|"
        r"prefs\s*\.|Preferences\s*\(|LittleFS\s*\.|delay\s*\(|"
        r"server\s*\.|malloc\s*\(|new\s+)")
    for name in isr_names:
        body = body_for(text, name) or ""
        checks.append((not forbidden.search(body),
                       f"ISR {name} has no I2C, logging, flash, allocation, or blocking calls"))
        if name != "criticalProtectionISR":
            continue
        ptt = re.search(r"GPIO\.out_w1ts\s*=\s*BIT\s*\(\s*RELAY_PTT_AVAILABLE_PIN\s*\)", body)
        hv = re.search(r"GPIO\.out1_w1ts\.val\s*=\s*BIT\s*\(\s*RELAY_3000V_TO_TUBE_PIN\s*-\s*32\s*\)", body)
        checks.append((bool(ptt and hv and ptt.start() < hv.start()),
                       f"ISR {name} writes GPIO15 PTT OFF then GPIO42 HV OFF"))

    # The setup helper must sample the CRITICAL level and keep outputs inhibited
    # before measurements, logs, preferences, or networking begin.
    init_body = body_for(text, "initializeCriticalProtectionInterrupts") or ""
    boot_samples = all(re.search(pattern, init_body) for pattern in (
        r"GPIO\.in\s*&\s*BIT\s*\(\s*INA_CRITICAL_PIN\s*\)",
        r"protectionLatched\s*=\s*true"))
    setup_body = body_for(text, "setup") or ""
    init_call = setup_body.find("initializeCriticalProtectionInterrupts")
    first_slow = re.search(r"measurements\.begin|appLogBegin|setupNetwork|server\.begin", setup_body)
    checks.append((boot_samples and init_call >= 0 and first_slow and init_call < first_slow.start(),
                   "startup samples IO16 and holds OFF before I2C/logging/network startup"))

    cause_storage = ("criticalCauses" in text and "criticalUnknown" in text and
                     bool(re.search(r"criticalCauses\s*\|=", text)) and
                     bool(re.search(r"criticalUnknown\s*=\s*true", text)))
    checks.append((cause_storage, "cause state retains accumulated and unknown causes"))

    failed = 0
    for passed, label in checks:
        print(("PASS" if passed else "FAIL") + ": " + label)
        if not passed:
            failed += 1
    print(f"Stage 03 static QA: {len(checks) - failed}/{len(checks)} checks passed")
    return failed == 0

if __name__ == "__main__":
    if not SOURCE.is_file():
        print("ERROR: repository source not found:", SOURCE)
        sys.exit(2)
    sys.exit(0 if tests() else 1)
