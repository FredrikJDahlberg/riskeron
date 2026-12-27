#!/usr/bin/env python3
"""Runs risk_server on a seqeron cluster of three members on this computer, and kills the leader's node.

Every member has a risk_server with another backend; two have an instance of risk_feed. In each round everything on the
leader's node is killed at once (kill -9), the others go on, and the node comes back. In the end:

- no process was fenced, though snapshot rounds compared the replicas all along;
- no cut has more than one completed run on the log;
- no query or trade check got two replies, and none was left without one;
- orders were opened, and closed again whichever instance of the feed was lost;
- the servers that came back restored a snapshot;
- every replica had the same state, digest for digest, whenever it adopted a run.

    cmake --build <build> --target risk_server risk_feed
    src/test/scripts/cluster_test.py --build <build> --jar <seqeron 0.20.0 uber jar> [--rounds 2] [--keep]

It uses ports from 9500 and a directory of its own, so another cluster can run beside it. Takes one to two minutes.
"""

import argparse
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MEMBERS = range(3)
PORT_BASE = "9500"
# How long Aeron takes the files of a killed process to be in use; a member started sooner gives up.
LIVENESS_SECONDS = 11
FEEDS = {0: "RISK-FEED-A", 1: "RISK-FEED-B"}
JAVA = ["java"] + [f"--add-opens=java.base/{package}=ALL-UNNAMED" for package in (
    "sun.nio.ch", "java.lang", "java.lang.reflect", "jdk.internal.misc", "java.util.zip")]
# The feed keeps three, and some are on their way.
MAX_OPEN_ORDERS = 6
RUN = re.compile(r"^run cut=(\d+) completed=(\d+) backend=(\S+) .* open=\d+ state=(\w+)$", re.M)
FEED_RUN = re.compile(r"^run cut=(\d+) results=(\d+)", re.M)


class Failure(Exception):
    pass


class Cluster:
    def __init__(self, options, directory):
        self.options = options
        self.directory = directory
        self.processes = {member: [] for member in MEMBERS}  # (name, process, log)
        self.logs = []
        self.starts = 0
        self.environment = dict(os.environ, SEQERON_PORT_BASE=PORT_BASE)
        backends = subprocess.run(["uname"], capture_output=True, text=True).stdout.strip() == "Darwin"
        self.backends = ["metal" if backends else "cpu", "cpu", "reference"]

    def aeron_dir(self, member):
        return str(self.directory / f"aeron-{member}")

    def spawn(self, member, name, command, **environment):
        self.starts += 1
        log = self.directory / f"{self.starts:02}-{name}-{member}.log"
        with open(log, "w") as out:
            process = subprocess.Popen(command, stdout=out, stderr=subprocess.STDOUT, cwd=self.directory,
                                       env=dict(self.environment, **environment))
        self.processes[member].append((name, process, log))
        self.logs.append((member, name, log))
        return log

    def java(self, member, name, main, properties):
        return self.spawn(member, name, JAVA + [f"-D{key}={value}" for key, value in properties.items()] +
                          ["-cp", self.options.jar, main])

    def start_member(self, member):
        return self.java(member, "member", "org.limitless.seqeron.sequencer.SequencerServer", {
            "sequencer.memberId": member, "sequencer.hosts": "localhost,localhost,localhost",
            "sequencer.baseDir": self.directory / "cluster", "sequencer.aeronDir": self.aeron_dir(member)})

    def start_applications(self, member):
        def proxy(name, client_id, source_id, **more):
            self.java(member, "proxy-" + name, "org.limitless.seqeron.proxy.ClientProxy", {
                "proxy.hostName": name, "proxy.memberId": member, "proxy.aeronDir": self.aeron_dir(member),
                "proxy.ingressEndpoints": ",".join(f"{m}=localhost:{int(PORT_BASE) + 10 * m + 2}" for m in MEMBERS),
                "proxy.sourceId": source_id, "proxy.clientId": client_id,
                "proxy.snapshotDir": self.directory / f"snapshots-{name}-{member}",
                **{"proxy." + key: value for key, value in more.items()}})

        common = {"SEQERON_NODE_MEMBER_ID": str(member), "SEQERON_AERON_DIR": self.aeron_dir(member)}
        build = Path(self.options.build).resolve()
        proxy("risk-server", 24, 20)
        self.spawn(member, "server", [build / "risk_server"], RISKERON_LOG_RUNS="1",
                   RISKERON_BACKEND=self.backends[member], **common)
        if member in FEEDS:
            proxy(FEEDS[member], 25, 21, gatewayName=FEEDS[member])
            self.spawn(member, "feed", [build / "risk_feed"], RISKERON_FEED_NAME=FEEDS[member],
                       RISKERON_FEED_RUN_INTERVAL_MS="1000", RISKERON_FEED_QUERY_INTERVAL_MS="200", **common)

    def kill(self, member):
        for _, process, _ in self.processes[member]:
            process.kill()
        for _, process, _ in self.processes[member]:
            process.wait()
        self.processes[member] = []

    def stop(self):
        everything = [entry for member in MEMBERS for entry in reversed(self.processes[member])]
        for _, process, _ in everything:
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
        for _, process, _ in everything:
            try:
                process.wait(10)
            except subprocess.TimeoutExpired:
                process.kill()

    def text(self, member, name):
        """The log of the running process with this name."""
        return next(log for n, _, log in self.processes[member] if n == name).read_text()

    def check_alive(self):
        for member in MEMBERS:
            for name, process, log in self.processes[member]:
                if process.poll() is not None:
                    raise Failure(f"{name} on member {member} ended with {process.returncode}:\n"
                                  + "\n".join(log.read_text().splitlines()[-15:]))

    def wait(self, what, condition, seconds=60):
        started = time.monotonic()
        while time.monotonic() < started + seconds:
            self.check_alive()
            result = condition()
            if result is not None and result is not False:
                print(f"  {what}: {time.monotonic() - started:.1f} s", flush=True)
                return result
            time.sleep(0.1)
        raise Failure(f"timed out: {what}")

    def alive(self):
        return [member for member in MEMBERS if self.processes[member]]

    def leader(self):
        for member in self.alive():
            edges = re.findall(r"^# (not leading|leading)$", self.text(member, "server"), re.M)
            if edges and edges[-1] == "leading":
                return member
        return None

    def vary_backend(self, member):
        """Without Metal two members have the same backend. If those two lead first, the next leader has to have another,
        or nothing shows that one backend can go on from another's runs."""
        if self.backends[member] == self.backends[self.leader()]:
            self.backends[member] = "reference" if self.backends[member] == "cpu" else "cpu"

    def newest_cut(self, member):
        runs = RUN.findall(self.text(member, "server"))
        return int(runs[-1][0]) if runs else 0

    def wait_for_runs(self, count):
        for _ in range(count):
            cut = max(self.newest_cut(member) for member in self.alive())
            self.wait("another run on every replica",
                      lambda: all(self.newest_cut(member) > cut for member in self.alive()))


def verify(cluster):
    by_cut = {}
    adopted = 0
    for member, name, log in cluster.logs:
        text = log.read_text()
        if name in ("server", "feed") and re.search(r"^# (fenced|the host)|error|exception", text, re.M | re.I):
            raise Failure(f"{log}:\n" + text[-1500:])
        if "which is not open" in text:
            raise Failure(f"a second reply to a query: {log}")
        if name == "server":
            cuts = [run[0] for run in RUN.findall(text)]
            if len(cuts) != len(set(cuts)):
                raise Failure(f"a cut adopted twice: {log}")
            for cut, *rest in RUN.findall(text):
                adopted += 1
                by_cut.setdefault(cut, {}).setdefault(tuple(rest), set()).add(member)
        if name == "feed":
            cuts = [run[0] for run in FEED_RUN.findall(text)]
            if len(cuts) != len(set(cuts)):
                raise Failure(f"two completed runs of a cut on the log: {log}")
    different = {cut: versions for cut, versions in by_cut.items() if len(versions) != 1}
    if different:
        raise Failure(f"replicas differ: {different}")
    shared = sum(len(members) == 3 for versions in by_cut.values() for members in versions.values())
    backends = {}
    for versions in by_cut.values():
        for _, backend, _ in versions:
            backends[backend] = backends.get(backend, 0) + 1
    if shared == 0 or len(backends) < 2:
        raise Failure(f"proves nothing: {shared} runs seen by all, backends {backends}")
    checks = sum(log.read_text().count("check cut=") for _, name, log in cluster.logs if name == "feed")
    if checks == 0:
        raise Failure("no trade check had a result")
    orders = [[int(count) for count in re.findall(r" orders=(\d+) ", log.read_text())]
              for _, name, log in cluster.logs if name == "server"]
    if max(map(max, filter(None, orders)), default=0) == 0:
        raise Failure("no order was opened")
    if any(counts and counts[-1] > MAX_OPEN_ORDERS for counts in orders):
        raise Failure(f"orders were left open: {[counts[-1] for counts in orders if counts]}")
    restored = sum("# restoring a snapshot" in log.read_text() for _, name, log in cluster.logs if name == "server")
    if restored == 0:
        raise Failure("no server restored a snapshot")
    print(f"{len(by_cut)} runs, of as many cuts, by backend {backends}; adopted {adopted} times, {shared} of them by all "
          f"three members, always with the same state; {checks} trade checks; {restored} servers restored a snapshot")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", required=True, help="CMake build directory with risk_server and risk_feed")
    parser.add_argument("--jar", required=True, type=lambda path: str(Path(path).resolve()))
    parser.add_argument("--rounds", type=int, default=2, help="how many times to kill the leader")
    parser.add_argument("--keep", action="store_true", help="keep the logs of a run that passes")
    options = parser.parse_args()

    directory = Path(tempfile.mkdtemp(prefix="riskeron-cluster-"))
    print(f"logs in {directory}")
    cluster = Cluster(options, directory)
    passed = False
    try:
        logs = [cluster.start_member(member) for member in MEMBERS]
        cluster.wait("members running", lambda: all("Running" in log.read_text() for log in logs))
        # Rounds often enough for some to fall into the test.
        topology = (Path(__file__).resolve().parents[3] / "deploy/topology.xml").read_text()
        (directory / "topology.xml").write_text(re.sub(r'<snapshots interval="\d+"', '<snapshots interval="5"', topology))
        loaded = subprocess.run(
            JAVA + ["-Dclusterctl.memberId=0", f"-Dclusterctl.baseDir={directory / 'cluster'}",
                    f"-Dclusterctl.aeronDir={cluster.aeron_dir(0)}", "-cp", options.jar,
                    "org.limitless.seqeron.tools.ClusterCtl", "load-topology", str(directory / "topology.xml")],
            env=cluster.environment, capture_output=True, text=True, timeout=60)
        if loaded.returncode != 0:
            raise Failure("load-topology:\n" + loaded.stdout + loaded.stderr)
        cluster.wait("replay served", lambda: all("serving replay" in log.read_text() for log in logs))
        for member in MEMBERS:
            cluster.start_applications(member)
        cluster.wait("a leader", lambda: cluster.leader() is not None)
        cluster.wait("first run", lambda: all(cluster.newest_cut(member) for member in MEMBERS))
        cluster.wait_for_runs(4)

        for _ in range(options.rounds):
            leader = cluster.leader()
            print(f"killing the leader, member {leader}")
            cluster.kill(leader)
            killed = time.monotonic()
            cluster.wait("another leader", lambda: cluster.leader() is not None)
            cluster.wait_for_runs(3)
            time.sleep(max(0.0, killed + LIVENESS_SECONDS - time.monotonic()))
            print(f"starting member {leader} again")
            cluster.vary_backend(leader)
            log = cluster.start_member(leader)
            cluster.wait("member running", lambda: "serving replay" in log.read_text())
            cluster.start_applications(leader)
            cluster.wait("caught up", lambda: "# caught up" in cluster.text(leader, "server"))
            cluster.wait_for_runs(4)

        # A query that is never answered stays open for good, and a failover is when one could be forgotten.
        cluster.wait("every query answered", lambda: all(
            re.findall(r" open=(\d+) ", cluster.text(member, "server"))[-1] == "0" for member in MEMBERS))
        cluster.check_alive()
        cluster.stop()
        verify(cluster)
        passed = True
        return 0
    except Failure as failure:
        print(f"FAILED: {failure}\nsee {directory}", file=sys.stderr)
        return 1
    finally:
        cluster.stop()
        if passed and not options.keep:
            shutil.rmtree(directory)


if __name__ == "__main__":
    sys.exit(main())
