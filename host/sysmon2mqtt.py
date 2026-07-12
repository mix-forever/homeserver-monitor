#!/usr/bin/env python3
"""
sysmon2mqtt — uniwersalny daemon monitoringu dla hostów Linux (Proxmox, OMV, Debian...).

Odczytuje: CPU load, RAM, temperatury (CPU / płyta / dyski przez hwmon), użycie dysków,
uptime, oraz publikuje wszystko na MQTT z Home Assistant auto-discovery i LWT.

Wymagania:
    apt install python3-psutil python3-paho-mqtt
    modprobe drivetemp   (+ echo drivetemp >> /etc/modules)  # temperatury SATA bez smartctl
    sensors-detect       # na X99 zwykle: modprobe nct6775

Konfiguracja przez zmienne środowiskowe (patrz sysmon2mqtt.service) lub wartości domyślne niżej.
"""

import json
import logging
import os
import signal
import socket
import time
from pathlib import Path

import psutil
import paho.mqtt.client as mqtt

# ---------------------------------------------------------------- konfiguracja
MQTT_HOST = os.environ.get("SYSMON_MQTT_HOST", "192.168.1.10")
MQTT_PORT = int(os.environ.get("SYSMON_MQTT_PORT", "1883"))
MQTT_USER = os.environ.get("SYSMON_MQTT_USER") or None
MQTT_PASS = os.environ.get("SYSMON_MQTT_PASS") or None
INTERVAL = int(os.environ.get("SYSMON_INTERVAL", "15"))          # sekundy
HOSTNAME = os.environ.get("SYSMON_HOSTNAME", socket.gethostname())
BASE = f"sysmon/{HOSTNAME}"                                       # sysmon/<host>/...
DISCOVERY_PREFIX = os.environ.get("SYSMON_HA_PREFIX", "homeassistant")
# Punkty montowania do raportowania użycia dysku, rozdzielone przecinkami:
MOUNTS = [m for m in os.environ.get("SYSMON_MOUNTS", "/").split(",") if m]

log = logging.getLogger("sysmon2mqtt")
logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")

# ---------------------------------------------------------------- sensory hwmon


def read_hwmon_temps() -> dict[str, float]:
    """
    Zwraca {przyjazna_nazwa: temp_C} dla wszystkich sensorów w /sys/class/hwmon.
    Obejmuje: k10temp/coretemp (CPU), nct67xx (płyta), drivetemp (SATA), nvme.
    """
    temps: dict[str, float] = {}
    for hw in sorted(Path("/sys/class/hwmon").glob("hwmon*")):
        try:
            chip = (hw / "name").read_text().strip()
        except OSError:
            continue

        # Dla drivetemp/nvme dołącz model dysku, żeby rozróżnić 4 sztuki w RAID
        device_id = ""
        model_file = hw / "device" / "model"
        if chip in ("drivetemp", "nvme") and model_file.exists():
            device_id = "_" + model_file.read_text().strip().replace(" ", "_")
            # dopisz nr seryjny gdy modele identyczne (4x ten sam dysk w RAID5)
            block = list((hw / "device" / "block").glob("*")) if (hw / "device" / "block").exists() else []
            if block:
                device_id += "_" + block[0].name  # np. _sda

        for temp_input in sorted(hw.glob("temp*_input")):
            idx = temp_input.name.removesuffix("_input")          # temp1
            label_file = hw / f"{idx}_label"
            label = label_file.read_text().strip() if label_file.exists() else idx
            try:
                value = int(temp_input.read_text()) / 1000.0
            except (OSError, ValueError):
                continue
            if value <= 0 or value > 150:                          # odfiltruj śmieciowe odczyty
                continue
            key = f"{chip}{device_id}_{label}".lower().replace(" ", "_")
            temps[key] = round(value, 1)
    return temps


def cpu_package_temp(temps: dict[str, float]) -> float | None:
    """Wybiera 'główną' temperaturę CPU z odczytów hwmon (k10temp Tctl / coretemp Package)."""
    for pattern in ("k10temp_tctl", "k10temp_tdie", "coretemp_package", "coretemp_temp1"):
        for key, val in temps.items():
            if key.startswith(pattern):
                return val
    return None


# ---------------------------------------------------------------- zbieranie metryk


def collect() -> dict:
    temps = read_hwmon_temps()
    vm = psutil.virtual_memory()
    load1, load5, load15 = os.getloadavg()

    data: dict = {
        "cpu_percent": psutil.cpu_percent(interval=None),
        "load_1": round(load1, 2),
        "load_5": round(load5, 2),
        "load_15": round(load15, 2),
        "ram_percent": vm.percent,
        "ram_used_gb": round(vm.used / 2**30, 2),
        "ram_total_gb": round(vm.total / 2**30, 2),
        "uptime_days": round((time.time() - psutil.boot_time()) / 86400, 2),
        "cpu_temp": cpu_package_temp(temps),
        "temps": temps,
    }
    for mount in MOUNTS:
        try:
            du = psutil.disk_usage(mount)
        except OSError:
            continue
        key = "root" if mount == "/" else mount.strip("/").replace("/", "_")
        data[f"disk_{key}_percent"] = du.percent
        data[f"disk_{key}_free_gb"] = round(du.free / 2**30, 1)
    return data


# ---------------------------------------------------------------- HA discovery


def flat_metrics(data: dict) -> dict[str, float]:
    """Spłaszcza payload: metryki top-level + temps.* jako temp_<nazwa>."""
    out = {k: v for k, v in data.items() if k != "temps" and v is not None}
    out.update({f"temp_{k}": v for k, v in data["temps"].items()})
    return out


def publish_discovery(client: mqtt.Client, data: dict) -> None:
    device = {
        "identifiers": [f"sysmon_{HOSTNAME}"],
        "name": f"Sysmon {HOSTNAME}",
        "manufacturer": "sysmon2mqtt",
        "model": "linux-host",
    }
    for key in flat_metrics(data):
        is_temp = key == "cpu_temp" or key.startswith("temp_")
        cfg = {
            "name": key.replace("_", " "),
            "unique_id": f"sysmon_{HOSTNAME}_{key}",
            "state_topic": f"{BASE}/state",
            "value_template": f"{{{{ value_json.{key} }}}}",
            "availability_topic": f"{BASE}/status",
            "device": device,
            "state_class": "measurement",
        }
        if is_temp:
            cfg.update(device_class="temperature", unit_of_measurement="°C")
        elif key.endswith("_percent"):
            cfg.update(unit_of_measurement="%")
        elif key.endswith("_gb"):
            cfg.update(unit_of_measurement="GB", device_class="data_size")
        elif key == "uptime_days":
            cfg.update(unit_of_measurement="d")
        topic = f"{DISCOVERY_PREFIX}/sensor/sysmon_{HOSTNAME}/{key}/config"
        client.publish(topic, json.dumps(cfg), retain=True)
    log.info("HA discovery: opublikowano %d encji", len(flat_metrics(data)))


# ---------------------------------------------------------------- main loop

_running = True


def _stop(signum, _frame):
    global _running
    log.info("Otrzymano sygnał %s — kończę.", signum)
    _running = False


def _mqtt_client() -> mqtt.Client:
    """paho-mqtt 1.x (apt na Debianie 12/bookworm, np. OMV) nie zna parametru
    callback_api_version — pojawił się dopiero w 2.x (Debian 13/trixie).
    Kod nie rejestruje żadnych callbacków, więc to jedyna różnica istotna tutaj."""
    if hasattr(mqtt, "CallbackAPIVersion"):
        return mqtt.Client(
            callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
            client_id=f"sysmon_{HOSTNAME}",
        )
    return mqtt.Client(client_id=f"sysmon_{HOSTNAME}")


def main() -> None:
    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)

    client = _mqtt_client()
    if MQTT_USER:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.will_set(f"{BASE}/status", "offline", retain=True)      # LWT
    client.connect(MQTT_HOST, MQTT_PORT, keepalive=60)
    client.loop_start()
    client.publish(f"{BASE}/status", "online", retain=True)

    psutil.cpu_percent(interval=None)  # pierwsze wywołanie kalibruje licznik
    discovery_done = False

    while _running:
        data = collect()
        if not discovery_done:
            publish_discovery(client, data)
            discovery_done = True
        payload = flat_metrics(data)
        client.publish(f"{BASE}/state", json.dumps(payload), retain=False)
        log.debug("Publikacja: %s", payload)
        time.sleep(INTERVAL)

    client.publish(f"{BASE}/status", "offline", retain=True)
    client.loop_stop()
    client.disconnect()


if __name__ == "__main__":
    main()
