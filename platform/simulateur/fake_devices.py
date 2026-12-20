"""
Faux objets pour tester la plateforme SANS le pont ni l'ESP32.
Reproduit les sujets et champs REELS du firmware Wokwi (messages de Jihane),
au format que la plateforme recevra : cloud/home/<piece>/<appareil>/<canal>
(avec received_at, comme le fera la passerelle).

Usage :
  pip install paho-mqtt
  python fake_devices.py                 # scénario normal
  python fake_devices.py --scenario gas  # fuite de gaz progressive
  python fake_devices.py --scenario card # 5 cartes refusées puis verrouillage 30 s
  python fake_devices.py --no-reply      # ignore les commandes (test d'échec T4)
"""
import argparse, hashlib, hmac, json, random, threading, time
from datetime import datetime, timezone
import paho.mqtt.client as mqtt

GAS_ATTENTION, GAS_CRITICAL = 3740, 3890

p = argparse.ArgumentParser()
p.add_argument("--host", default="localhost")
p.add_argument("--port", type=int, default=1883)
p.add_argument("--scenario", choices=["normal", "gas", "card"], default="normal")
p.add_argument("--no-reply", action="store_true")
p.add_argument("--quiet", action="store_true", help="pas de télémétrie, répond seulement aux commandes")
p.add_argument("--card", help="envoie une carte RFID (UID, ex. 11223344) puis quitte")
p.add_argument("--hmac-key", default="change_me", help="clé HMAC (la même que HMAC_KEY du .env)")
p.add_argument("--lockout-s", type=int, default=30)
a = p.parse_args()

def now():
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

def msg(dev_id, values, **extra):
    d = {"id": dev_id, "ts": now(), "received_at": now(), "values": values}
    d.update(extra)
    return json.dumps(d)

state = {
    "bathroom/lamp":   {"on": False},
    "bedroom/fan":     {"on": False},
    "bedroom/window":  {"open": False},
    "entrance/door":   {"open": False, "lockout": False},
    "entrance/buzzer": {"mode": "off"},
    "kitchen/valve":   {"open": True},
    "kitchen/led":     {"color": "green"},
    "kitchen/kbuzzer": {"mode": "off"},
}
gas = 1500

c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)

def pub(topic, payload, qos=0, retain=False):
    c.publish("cloud/home/" + topic, payload, qos=qos, retain=retain)

def publish_state(key, cmd_id=None):
    extra = {"cmd_id": cmd_id} if cmd_id else {}
    pub(key + "/state", msg(key.replace("/", "-") + "-01", state[key], **extra), qos=1, retain=True)

def on_connect(cl, ud, flags, rc, props=None):
    cl.subscribe("cloud/home/+/+/cmd", qos=1)
    pub("system/esp32/status", json.dumps({"id": "system-esp32-01", "ts": now(),
        "received_at": now(), "values": {"online": True}}), qos=1, retain=True)
    for k in state:
        publish_state(k)
    print("connecté, en attente de commandes...")

def on_message(cl, ud, m):
    try:
        data = json.loads(m.payload)
        parts = m.topic.split("/")
        key = parts[2] + "/" + parts[3]
    except Exception:
        return
    print("commande reçue :", m.topic, data)
    if a.no_reply or key not in state:
        return
    vals = data.get("values", {})
    if key == "entrance/door":
        if vals.get("reset_lockout"):
            state[key]["lockout"] = False
        if "open" in vals:
            state[key]["open"] = bool(vals["open"])
        if vals.get("lockout"):
            state[key]["lockout"] = True
            pub("entrance/door/event", msg("entrance-door-01", {"type": "lockout_started", "duration_s": a.lockout_s}), qos=1)
            def end_lockout():
                state["entrance/door"]["lockout"] = False
                pub("entrance/door/event", msg("entrance-door-01", {"type": "lockout_ended"}), qos=1)
                publish_state("entrance/door")
            threading.Timer(a.lockout_s, end_lockout).start()
    elif key == "kitchen/valve" and vals.get("open") and gas >= GAS_ATTENTION:
        print("vanne : ouverture refusée (air non sûr)")
        return
    else:
        state[key].update(vals)
    time.sleep(0.5)
    publish_state(key, data.get("cmd_id"))

c.on_connect, c.on_message = on_connect, on_message
c.will_set("cloud/home/system/esp32/status",
           json.dumps({"id": "system-esp32-01", "values": {"online": False}}), qos=1, retain=True)
c.connect(a.host, a.port)
c.loop_start()

if a.card:
    h = hmac.new(a.hmac_key.encode(), a.card.upper().encode(), hashlib.sha256).hexdigest()
    time.sleep(1.5)
    pub("entrance/rfid/event", msg("entrance-rfid-01", {"uid_hmac": h}), qos=1)
    time.sleep(1.5)
    raise SystemExit

tick, critical_sent, last_color = 0, False, "green"
while True:
    if a.quiet:
        time.sleep(1)
        continue
    tick += 1
    pub("bathroom/presence/telemetry",
        msg("bathroom-presence-01", {"present": random.random() < 0.5, "distance_cm": random.randint(30, 120)}))
    if not state["bathroom/lamp"]["on"]:
        lux = random.randint(300, 3000)
        pub("bathroom/light/telemetry", msg("bathroom-light-01", {"lux_raw": lux, "dark": lux < 1500}))
    pub("bedroom/climate/telemetry",
        msg("bedroom-climate-01", {"temperature_c": round(random.uniform(24, 31), 1),
                                    "humidity_pct": random.randint(35, 60)}))
    gas = random.randint(1200, 1800) if a.scenario != "gas" else min(4095, 1500 + tick * 120)
    pub("kitchen/gas/telemetry", msg("kitchen-gas-01", {"raw": gas, "smoothed": gas}))

    color = "green" if gas < GAS_ATTENTION else ("orange" if gas < GAS_CRITICAL else "red")
    if color != last_color:
        state["kitchen/led"]["color"], last_color = color, color
        publish_state("kitchen/led")
    if gas >= GAS_CRITICAL and not critical_sent:
        critical_sent = True
        pub("kitchen/gas/event", msg("kitchen-gas-01", {"type": "gas_critical", "smoothed": gas}), qos=1)
        state["kitchen/valve"]["open"] = False
        publish_state("kitchen/valve")

    if a.scenario == "card":
        if tick <= 5:
            pub("entrance/rfid/event", msg("entrance-rfid-01", {"uid_hmac": "0" * 63 + str(tick)}), qos=1)
        if tick == 6:
            pub("entrance/door/event", msg("entrance-door-01", {"type": "lockout_started", "duration_s": 30}), qos=1)
            state["entrance/door"]["lockout"] = True
            publish_state("entrance/door")
        if tick == 21:
            pub("entrance/door/event", msg("entrance-door-01", {"type": "lockout_ended"}), qos=1)
            state["entrance/door"]["lockout"] = False
            publish_state("entrance/door")
    time.sleep(2)
