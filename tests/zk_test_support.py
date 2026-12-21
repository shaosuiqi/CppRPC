#!/usr/bin/env python3
from pathlib import Path
import os
import select
import socket
import socketserver
import subprocess
import time
import threading


def stop(server):
    if server is not None and server.poll() is None:
        server.terminate()
        try:
            server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            server.kill()
            server.wait()


def start(root, dataset, port, log):
    java = os.environ.get("CPPRPC_JAVA", "java")
    jars = Path(os.environ.get("CPPRPC_ZOOKEEPER_JARS", "/usr/share/java"))
    jar_names = ("zookeeper.jar", "zookeeper-jute.jar", "slf4j-api.jar",
                 "slf4j-simple.jar", "metrics-core.jar", "snappy-java.jar")
    classpath = os.pathsep.join(str(jars / name) for name in jar_names)
    data_dir = root / dataset
    data_dir.mkdir(exist_ok=True)
    config = root / "zoo.cfg"
    config.write_text(f"tickTime=300\ndataDir={data_dir}\nclientPort={port}\n"
                      "clientPortAddress=127.0.0.1\nadmin.enableServer=false\n",
                      encoding="utf-8")
    process = subprocess.Popen(
        [java, "-Dzookeeper.sasl.client=false", "-cp", classpath,
         "org.apache.zookeeper.server.quorum.QuorumPeerMain", str(config)],
        stdout=log, stderr=log,
    )
    for _ in range(200):
        if process.poll() is not None:
            raise RuntimeError("ZooKeeper exited during startup")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.1):
                return process
        except OSError:
            time.sleep(0.025)
    stop(process)
    raise RuntimeError("ZooKeeper did not open its test socket")


def expect(client, message):
    if not select.select([client.stdout], [], [], 14)[0]:
        raise RuntimeError(f"timed out waiting for client stage {message!r}")
    actual = client.stdout.readline().decode().strip()
    if actual != message:
        raise RuntimeError(f"expected {message!r}, received {actual!r}")


class Relay(socketserver.BaseRequestHandler):
    def handle(self):
        try:
            with socket.create_connection(("127.0.0.1", self.server.backend), timeout=0.1) as upstream:
                while not self.server.stopping.is_set():
                    readable, _, _ = select.select([self.request, upstream], [], [], 0.05)
                    for source in readable:
                        data = source.recv(16384)
                        if not data:
                            return
                        target = upstream if source is self.request else self.request
                        target.sendall(data)
        except OSError:
            return


class Proxy(socketserver.ThreadingTCPServer):
    allow_reuse_address = True

    def __init__(self, port, backend):
        super().__init__(("127.0.0.1", port), Relay)
        self.backend = backend
        self.stopping = threading.Event()
        self.thread = threading.Thread(target=self.serve_forever, kwargs={"poll_interval": 0.02})
        self.thread.start()

    def close(self):
        self.stopping.set()
        self.shutdown()
        self.server_close()
        self.thread.join()


def await_expiration(logfile):
    deadline = time.monotonic() + 11
    while time.monotonic() < deadline:
        if "Expiring session" in logfile.read_text(encoding="utf-8", errors="replace"):
            return
        time.sleep(0.05)
    raise RuntimeError("ZooKeeper did not expire the isolated session")


def free_port():
    with socket.socket() as temporary:
        temporary.bind(("127.0.0.1", 0))
        return temporary.getsockname()[1]


def settings(path, port, zkport, options=None):
    parameters = {"rpcserverip": "127.0.0.1", "rpcserverport": port,
                  "zookeeperip": "127.0.0.1", "zookeeperport": zkport}
    parameters.update(options or {})
    path.write_text("".join(f"{key}={value}\n" for key, value in parameters.items()), encoding="ascii")
    return path


def launch_service(binary, config, log, mode=()):
    server = subprocess.Popen([binary, *mode, "-i", config], stdout=log, stderr=log)
    deadline = time.monotonic() + 12
    while time.monotonic() < deadline:
        if server.poll() is not None:
            break
        if "RpcProvider start service" in Path(log.name).read_text(errors="replace"):
            return server
        time.sleep(.05)
    stop(server)
    raise RuntimeError("Krpc server did not start")


def command(probe, text):
    probe.stdin.write((text + "\n").encode())
    if not select.select([probe.stdout], [], [], 10)[0]:
        raise RuntimeError("discovery probe timed out")
    response = probe.stdout.readline().decode().strip()
    if not response:
        raise RuntimeError("discovery probe exited")
    return response


def await_nodes(probe, ports):
    expected = "nodes" + "".join(f" {port}" for port in sorted(ports))
    deadline = time.monotonic() + 12
    while time.monotonic() < deadline:
        if command(probe, "nodes") == expected:
            return
        time.sleep(.05)
    raise RuntimeError(f"Discovery did not reach {expected}")
