#!/usr/bin/env python3
"""Real ZooKeeper, isolated loopback proxy and generated Protobuf client."""
from pathlib import Path
import select
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from zk_test_support import (Proxy, await_nodes, command, expect, free_port,
                             launch_service, settings, start, stop)


def until(predicate, message, seconds=12):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(.05)
    raise RuntimeError(message)


def owner(admin, port):
    response = command(admin, f"owner {port}").split()
    if response[0] != "owner":
        raise RuntimeError("invalid owner response")
    return int(response[1])


def admin_ok(admin, request):
    if command(admin, request) != "ok":
        raise RuntimeError(f"admin command failed: {request}")


def rpc_ready(probe, ports):
    expected = {f"rpc {port}" for port in ports}
    until(lambda: command(probe, "rpc") in expected, "discovered RPC unavailable")


def main():
    binary = sys.argv[1]
    with TemporaryDirectory(prefix="krpc-registry-") as name:
        root = Path(name)
        processes = []
        proxy = None
        zk = None
        with (root / "zk.log").open("wb") as zk_log:
            try:
                zkport = free_port()
                zk = start(root, "data", zkport, zk_log)
                proxy = Proxy(0, zkport)
                proxy_port = proxy.server_address[1]
                ports = []
                while len(ports) < 4:
                    port = free_port()
                    if port not in ports and port not in (proxy_port, zkport):
                        ports.append(port)
                one, two, direct, temporary = ports

                def config(tag, port, registry_port):
                    return settings(root / (tag + ".conf"), port, registry_port,
                                    {"rpcworkers": 2, "rpciothreads": 1})

                def launch_probe(mode, tag, cfg):
                    with (root / (tag + ".err")).open("wb") as err:
                        proc = subprocess.Popen([binary, mode, "-i", cfg], stdin=subprocess.PIPE,
                                                stdout=subprocess.PIPE, stderr=err, bufsize=0)
                    processes.append(proc)
                    return proc

                def launch(tag, port, registry_port):
                    with (root / (tag + ".log")).open("wb") as log:
                        proc = launch_service(binary, config(tag, port, registry_port),
                                              log, mode=("server",))
                    processes.append(proc)
                    return proc

                admin = launch_probe("admin", "admin", config("admin", direct, zkport))
                expect(admin, "admin ready")
                probe = launch_probe("probe", "probe", config("probe", one, proxy_port))
                expect(probe, "probe ready")
                await_nodes(probe, [])
                first = launch("first", one, proxy_port)
                await_nodes(probe, [one])
                rpc_ready(probe, [one])
                second = launch("second", two, proxy_port)
                await_nodes(probe, [one, two])
                stop(second)
                if second.returncode != 0:
                    raise RuntimeError("graceful server exit failed")
                await_nodes(probe, [one])
                second = launch("replacement", two, proxy_port)
                await_nodes(probe, [one, two])
                print("missing parent, repeated child watch, graceful removal: passed", flush=True)

                before = {port: owner(admin, port) for port in (one, two)}
                if not all(before.values()) or before[one] == before[two]:
                    raise RuntimeError("expected two distinct ephemeral owners")
                proxy.close()
                proxy = None
                third = launch("short-outage", direct, zkport)
                proxy = Proxy(proxy_port, zkport)
                await_nodes(probe, [one, two, direct])
                if {port: owner(admin, port) for port in before} != before:
                    raise RuntimeError("short outage unexpectedly replaced session")
                stop(third)
                await_nodes(probe, [one, two])
                print("short outage, node added while disconnected, same owners: passed", flush=True)

                error_log = root / "probe.err"
                failures = lambda: error_log.read_text(errors="replace").count("refresh failed, keeping prior nodes")
                before_failure = failures()
                admin_ok(admin, f"deny {temporary}")
                until(lambda: failures() > before_failure, "transient child read failure not observed")
                if command(probe, "nodes") != "nodes" + "".join(f" {p}" for p in sorted([one, two])):
                    raise RuntimeError("failed read replaced prior topology")
                admin_ok(admin, f"allow {temporary}")  # ACL change, no child-list event.
                await_nodes(probe, [one, two, temporary])
                admin_ok(admin, f"remove {temporary}")
                await_nodes(probe, [one, two])
                before_failure = failures()
                admin_ok(admin, f"oversized {temporary}")
                until(lambda: failures() > before_failure, "truncated node data was not rejected")
                if command(probe, "nodes") != "nodes" + "".join(f" {p}" for p in sorted([one, two])):
                    raise RuntimeError("truncated data replaced prior topology")
                admin_ok(admin, f"repair {temporary}")
                await_nodes(probe, [one, two, temporary])
                prior_owner = owner(admin, temporary)
                if not prior_owner:
                    raise RuntimeError("test node has no ephemeral owner")
                contender = launch_probe("register", "contender", config("contender", temporary, zkport))
                expect(contender, "registration pending")
                time.sleep(.55)
                if select.select([contender.stdout], [], [], 0)[0] or owner(admin, temporary) != prior_owner:
                    raise RuntimeError("registration replaced a live session's node")
                admin_ok(admin, f"remove {temporary}")
                expect(contender, "registered")
                current_owner = owner(admin, temporary)
                if not current_owner or current_owner == prior_owner:
                    raise RuntimeError("registration did not acquire a new owner")
                contender.stdin.close()
                if contender.wait(timeout=10) != 0:
                    raise RuntimeError("contender close failed")
                await_nodes(probe, [one, two])
                print("failed refresh retry, oversized data, retained list, registration collision: passed", flush=True)

                baseline_expiry = (root / "zk.log").read_text(errors="replace").count("Expiring session")
                proxy.close()
                proxy = None
                until(lambda: all(owner(admin, p) == 0 for p in before), "ephemeral nodes did not expire")
                # Provider A/B, explicit discovery probe, and its separate channel registry.
                until(lambda: (root / "zk.log").read_text(errors="replace").count("Expiring session")
                      >= baseline_expiry + 4, "not all isolated sessions expired")
                third = launch("long-outage", direct, zkport)
                proxy = Proxy(proxy_port, zkport)
                await_nodes(probe, [one, two, direct])
                after = {port: owner(admin, port) for port in before}
                if not all(after.values()) or any(after[p] == before[p] for p in before):
                    raise RuntimeError("registrations did not recover with new sessions")
                rpc_ready(probe, list(after) + [direct])
                first.kill()
                first.wait(timeout=5)
                await_nodes(probe, [two, direct])
                stop(second)
                await_nodes(probe, [direct])
                rpc_ready(probe, [direct])
                stop(third)
                await_nodes(probe, [])
                admin_ok(admin, "remove-parent")
                # Keep subscribed while the empty parent is removed and recreated.
                launch("recreated-parent", one, zkport)
                await_nodes(probe, [one])
                rpc_ready(probe, [one])
                print("expired sessions=4, new ephemeral owners=2, post-recovery watch and RPC: passed", flush=True)
            except Exception:
                for item in sorted([*root.glob("*.log"), *root.glob("*.err")]):
                    print(item.name, item.read_text(errors="replace")[-3000:], file=sys.stderr)
                raise
            finally:
                for proc in reversed(processes):
                    stop(proc)
                if proxy is not None:
                    proxy.close()
                stop(zk)


if __name__ == "__main__":
    main()
