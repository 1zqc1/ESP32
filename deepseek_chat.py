"""ESP32 bench01 MQTT telemetry and DeepSeek terminal chat."""

import getpass
import json
import os
from pathlib import Path
import re
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

import paho.mqtt.client as mqtt


def mqtt_settings():
    folder = Path(__file__).resolve().parent
    config = folder / "secrets.h"
    if not config.exists():
        config = folder / "secrets.example.h"
    sketch = config.read_text(encoding="utf-8") + "\n" + (folder / "JiangbanSlotTest.ino").read_text(encoding="utf-8")
    settings = {}
    for name in ("HOST", "PORT", "USER", "PASSWORD", "TOPIC"):
        key = "MQTT_" + name
        if key in os.environ:
            settings[name] = os.environ[key]
            continue
        match = re.search(r'\b' + key + r'(?:\[\])?\s*=\s*("(?:\\.|[^"\\])*"|\d+)\s*;', sketch)
        if not match:
            raise SystemExit(f"请设置环境变量 {key}")
        settings[name] = json.loads(match.group(1))
    if not settings['HOST']:
        raise SystemExit('请在 secrets.h 或环境变量 MQTT_HOST 中设置 MQTT 地址。')
    return settings


def reading_text(latest):
    if latest is None:
        return "本次启动后还没有收到设备上报。"
    received, packet = latest
    age = int(time.monotonic() - received)
    label = "上次读数已过期" if age > 30 else "最近收到的读数"
    return f"{label}（{age} 秒前收到）：{json.dumps(packet, ensure_ascii=False)}"


def ask(api_key, history, question, snapshot):
    base = os.getenv("DEEPSEEK_BASE_URL", "https://api.deepseek.com")
    system = (
        "你是 ESP32 实验台的中文助手，可以日常聊天或解释设备数据。"
        "设备问题以本轮读数为准。缺失、无效或过期时说明情况，不猜测当前值。"
        "固件没有上报湿度。fan_requested_on 表示控制请求，实际转速看 fan_rpm。"
        "你只能解释，不能操作设备。"
    )
    turn = {"role": "user", "content": f"设备快照：{snapshot}\n用户问题：{question}"}
    body = {"model": os.getenv("DEEPSEEK_MODEL", "deepseek-flash"),
            "thinking": {"type": "disabled"},
            "messages": [{"role": "system", "content": system}, *history, turn]}
    request = Request(base.rstrip("/") + "/chat/completions", json.dumps(body).encode(),
                      {"Content-Type": "application/json", "Authorization": "Bearer " + api_key})
    with urlopen(request, timeout=60) as response:
        answer = json.load(response)["choices"][0]["message"]["content"]
    if not isinstance(answer, str) or not answer.strip():
        raise ValueError("DeepSeek 返回了空回复")
    history.extend([turn, {"role": "assistant", "content": answer}])
    del history[:-12]
    return answer


def main():
    settings = mqtt_settings()
    key = os.getenv("DEEPSEEK_API_KEY") or getpass.getpass("DeepSeek API Key（隐藏输入）：").strip()
    if not key:
        raise SystemExit("需要 DeepSeek API Key 才能聊天。")
    latest = None

    def connected(client, userdata, flags, reason, properties):
        if reason.is_failure:
            print(f"MQTT 连接失败：{reason}")
        else:
            client.subscribe(settings["TOPIC"])

    def subscribed(client, userdata, mid, reasons, properties):
        print("MQTT 订阅被拒绝" if any(r.is_failure for r in reasons) else "已订阅设备读数")

    def message(client, userdata, msg):
        nonlocal latest
        try:
            packet = json.loads(msg.payload)
        except (ValueError, UnicodeError):
            return
        if isinstance(packet, dict) and packet.get("device_id") == "bench01" and not msg.retain:
            latest = time.monotonic(), packet

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    client.on_connect = connected
    client.on_subscribe = subscribed
    client.on_message = message
    if settings["USER"]:
        client.username_pw_set(settings["USER"], settings["PASSWORD"])
    client.connect_async(settings["HOST"], int(settings["PORT"]))
    client.loop_start()
    history = []
    print("可以开始聊天。输入 /data 查看最近读数，/quit 退出。")
    try:
        while True:
            question = input("你：").strip()
            if question == "/quit":
                break
            snapshot = reading_text(latest)
            if question == "/data":
                print(snapshot)
            elif question:
                try:
                    print("DeepSeek：", ask(key, history, question, snapshot))
                except HTTPError as error:
                    print(f"DeepSeek 请求失败（HTTP {error.code}），请核对密钥、模型和额度。")
                except (URLError, OSError, ValueError, KeyError, IndexError, TypeError) as error:
                    print(f"DeepSeek 请求失败：{error}")
    except (KeyboardInterrupt, EOFError):
        pass
    finally:
        client.disconnect()
        client.loop_stop()


if __name__ == "__main__":
    main()
