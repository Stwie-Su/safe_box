#!/usr/bin/env python3
"""在独立的 Broker 和数据目录中验证连接、开锁回执和遗嘱。"""
import argparse
import base64
import hashlib
import hmac
import json
import os
from pathlib import Path
import select
import signal
import shutil
import socket
import struct
import subprocess
import tempfile
import time


def run(args):
    return subprocess.run(args, capture_output=True, text=True, timeout=5)


def wait_for(fn, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = fn()
        if result:
            return result
        time.sleep(0.1)
    raise RuntimeError("等待验收结果超时")


def port_number():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def broker_ready(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.3):
            return True
    except OSError:
        return False


def start_broker(root, tls, output, port=None):
    port = port or port_number()
    config = root / "broker.conf"
    args = [f"listener {port} 127.0.0.1"]
    if tls:
        ca = root / "ca.crt"
        key = root / "key.pem"
        auth = root / "passwd"
        acl = root / "acl"
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
             "-keyout", str(key), "-out", str(ca)],
            capture_output=True, check=True, timeout=15)
        for i, user in enumerate(("device", "control", "observer")):
            create = ["-c"] if i == 0 else []
            subprocess.run(["mosquitto_passwd", "-b", *create, str(auth), user, user],
                           capture_output=True, check=True, timeout=5)
        acl.write_text("user device\ntopic read safe/cmd\ntopic write safe/status\n"
                       "topic write safe/log\nuser control\ntopic write safe/cmd\n"
                       "topic read safe/#\nuser observer\ntopic read safe/#\n")
        args += ["allow_anonymous false", f"certfile {ca}", f"keyfile {key}",
                 f"password_file {auth}", f"acl_file {acl}", "require_certificate false"]
    else:
        args.append("allow_anonymous true")
    config.write_text("\n".join(args) + "\n")
    broker = subprocess.Popen(["mosquitto", "-c", str(config)], stdout=output, stderr=output)
    return broker, port


def client_args(root, port, tls, user):
    args = ["-h", "127.0.0.1", "-p", str(port)]
    if tls:
        args += ["--cafile", str(root / "ca.crt")]
        if user:
            args += ["-u", user, "-P", user]
    return args


def status(args, online):
    result = run(["mosquitto_sub", *args, "-t", "safe/status", "-C", "1", "-W", "1"])
    if result.returncode == 0:
        message = json.loads(result.stdout)
        if message.get("online") == online and (not online or message.get("fw")):
            return message
    return None


def ack(path, request_id):
    for line in path.read_text().splitlines():
        if line.startswith("{"):
            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                continue
            if msg.get("req_id") == request_id:
                return msg
    return None


def command(args, request):
    result = run(["mosquitto_pub", *args, "-q", "1", "-t", "safe/cmd", "-m", json.dumps(request)])
    if result.returncode:
        raise RuntimeError("发送命令失败: " + result.stderr.strip())


def test_account(root):
    data = root / "data"
    data.mkdir()
    seed = os.urandom(20)
    user = {"id": 1, "name": "test-admin", "role": "admin", "auth_method": "pin",
            "pin_hash": "0" * 64, "pin_salt": "0" * 32, "enabled": True,
            "totp_enable": True, "totp_secret": base64.b32encode(seed).decode()}
    (data / "users.json").write_text(json.dumps({"version": 1, "users": [user]}))
    return seed


def totp(seed):
    counter = struct.pack(">Q", int(time.time()) // 30)
    digest = hmac.new(seed, counter, hashlib.sha1).digest()
    offset = digest[-1] & 15
    value = int.from_bytes(digest[offset:offset + 4], "big") & 0x7fffffff
    return f"{value % 1000000:06d}"


def check_commands(root, args, seed, processes):
    messages = root / "messages"
    with messages.open("w") as output:
        sub = subprocess.Popen(
            ["stdbuf", "-oL", "mosquitto_sub", *args, "-d", "-t", "safe/log"],
            stdout=output, stderr=subprocess.STDOUT)
        processes.append(sub)
        wait_for(lambda: "received SUBACK" in messages.read_text())
        # 先验证指令订阅就绪，避免将订阅竞争误判为鉴权失败。
        query = {"cmd": "query_status", "req_id": "query-test"}
        def query_status():
            command(args, query)
            return ack(messages, "query-test")
        wait_for(query_status)

        expired = {"cmd": "remote_unlock", "req_id": "old",
                   "params": {"ts": int(time.time()) - 121, "otp": "000000"}}
        command(args, expired)
        if wait_for(lambda: ack(messages, "old")).get("code") != 1005:
            raise RuntimeError("设备未拒绝过期开锁请求")
        unlock = {"cmd": "remote_unlock", "req_id": "unlock",
                  "params": {"ts": int(time.time()), "otp": totp(seed)}}
        command(args, unlock)
        if wait_for(lambda: ack(messages, "unlock")).get("code") != 0:
            raise RuntimeError("有效开锁请求未成功")

        log = root / "data" / "safe.log"
        wait_for(lambda: log.exists() and '"evt":"UNLOCK"' in log.read_text())
        command(args, unlock)

        def duplicate_seen():
            return any('"req_id":"unlock"' in line and '"code":1004' in line
                       for line in messages.read_text().splitlines())
        wait_for(duplicate_seen)
        if log.read_text().count('"evt":"UNLOCK"') != 1:
            raise RuntimeError("同一请求产生多次开锁动作")



def read_child(proc):
    if not select.select([proc.stdout], [], [], 5)[0]:
        raise RuntimeError("等待队列测试进程超时")
    return proc.stdout.readline().strip()


def verify_queue(root, queue_app, output, processes):
    broker, port = start_broker(root, False, output)
    processes.append(broker)
    wait_for(lambda: broker_ready(port))
    producer = subprocess.Popen(
        [str(queue_app), str(port)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=output, text=True)
    processes.append(producer)
    if read_child(producer) != "connected":
        raise RuntimeError("发送队列测试未连上 Broker")

    broker.terminate()
    broker.wait(timeout=3)
    producer.stdin.write("\n")
    producer.stdin.flush()
    if read_child(producer) != "2":
        raise RuntimeError("容量为 16 的发送队列应丢弃最早两条")

    # 暂停测试生产者，先让观察者订阅完成，再触发重连和补传。
    producer.send_signal(signal.SIGSTOP)
    try:
        broker, _ = start_broker(root, False, output, port)
        processes.append(broker)
        wait_for(lambda: broker_ready(port))
        messages = root / "queue-messages"
        with messages.open("w") as trace:
            sub = subprocess.Popen(
                ["stdbuf", "-oL", "mosquitto_sub", "-h", "127.0.0.1", "-p", str(port),
                 "-d", "-t", "safe/log"], stdout=trace, stderr=subprocess.STDOUT)
            processes.append(sub)
            wait_for(lambda: "received SUBACK" in messages.read_text())
    finally:
        producer.send_signal(signal.SIGCONT)

    def received():
        sequence = [json.loads(line)["seq"] for line in messages.read_text().splitlines()
                    if line.startswith('{"seq":') and line.endswith('}')]
        return sequence if len(sequence) >= 16 else None

    if wait_for(received) != list(range(2, 18)):
        raise RuntimeError("重连后队列补传顺序错误")
    producer.stdin.write("\n")
    producer.stdin.flush()
    if producer.wait(timeout=5) != 0:
        raise RuntimeError("发送队列测试进程异常退出")
    print("PASS 发送队列满载、丢弃和重连补传")

def verify(root, app_path, tls, queue_app):
    processes = []
    output_path = root / "output.log"
    with output_path.open("w") as output:
        try:
            broker, port = start_broker(root, tls, output)
            processes.append(broker)
            wait_for(lambda: broker_ready(port))
            xvfb = subprocess.Popen(
                ["Xvfb", "-displayfd", "1", "-screen", "0", "1280x800x24"],
                stdout=subprocess.PIPE, stderr=output, text=True)
            processes.append(xvfb)
            if not select.select([xvfb.stdout], [], [], 4)[0]:
                raise RuntimeError("Xvfb 启动超时")
            display = xvfb.stdout.readline().strip()
            if not display.isdecimal():
                raise RuntimeError("Xvfb 未分配显示号")

            seed = test_account(root)
            env = dict(os.environ, DISPLAY=f":{display}", SAFE_DATA_DIR=str(root / "data"),
                       SAFE_MQTT_HOST="127.0.0.1", SAFE_MQTT_PORT=str(port), SAFE_MQTT_OFF="0",
                       SAFE_MQTT_TLS="1" if tls else "0", SAFE_FACE_BACKEND="fake",
                       SAFE_ACTUATOR_BACKEND="mock", SAFE_TIME_BACKEND="sys",
                       SAFE_MQTT_CAFILE=str(root / "ca.crt") if tls else "",
                       SAFE_MQTT_USER="device" if tls else "", SAFE_MQTT_PASS="device" if tls else "")
            app = subprocess.Popen([str(app_path)], env=env, stdout=output, stderr=output)
            processes.append(app)
            args = client_args(root, port, tls, "control")
            wait_for(lambda: status(args, 1))
            if tls:
                anonymous = client_args(root, port, tls, None)
                if status(anonymous, 1):
                    raise RuntimeError("TLS Broker 允许匿名接入")
                check_commands(root, args, seed, processes)
            app.kill()
            app.wait(timeout=5)
            wait_for(lambda: status(args, 0))
            if queue_app:
                queue_root = root / "queue"
                queue_root.mkdir()
                verify_queue(queue_root, queue_app, output, processes)
        except (RuntimeError, ValueError, subprocess.SubprocessError) as error:
            print(error)
            print(output_path.read_text()[-6000:])
            return 1
        finally:
            for proc in reversed(processes):
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
    print("PASS MQTT 状态与遗嘱" + ("，TLS 开锁回执、防重放及时效校验" if tls else ""))
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", required=True, type=Path)
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--queue-app", type=Path)
    args = parser.parse_args()
    required = ["Xvfb", "mosquitto", "mosquitto_pub", "mosquitto_sub", "stdbuf"]
    if args.tls:
        required += ["openssl", "mosquitto_passwd"]
    if not all(shutil.which(exe) for exe in required):
        print("缺少 MQTT 端到端验收依赖")
        return 77
    with tempfile.TemporaryDirectory(prefix="safe-mqtt-test-") as tmp:
        return verify(Path(tmp), args.app.resolve(), args.tls, args.queue_app)


if __name__ == "__main__":
    raise SystemExit(main())
