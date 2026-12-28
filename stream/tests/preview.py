"""Host acceptance. Supply the candidate binary directory and existing consume binary."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

bin_dir, probe = map(lambda p: Path(p).resolve(), sys.argv[1:])
processes = []


def start(args, log):
    with log.open("wb") as out:
        env = dict(os.environ, G_MESSAGES_DEBUG="all") if args[0] == bin_dir / "preview" else None
        proc = subprocess.Popen(args, stdout=out, env=env)
    processes.append(proc)
    return proc


def wait_for(condition, limit=5):
    end = time.monotonic() + limit
    while not condition():
        if time.monotonic() >= end:
            raise RuntimeError(f"timeout at {condition.__code__.co_firstlineno}")
        time.sleep(.05)


def watch(count, path):
    return start(["gst-launch-1.0", "-v", "rtspsrc", "location=rtsp://127.0.0.1:8554/front/preview",
                  "protocols=tcp", "latency=50", "!", "rtph264depay", "!", "h264parse", "!",
                  "avdec_h264", "!", "video/x-raw,format=I420", "!", "identity", f"eos-after={count + 1}", "!",
                  "fakesink", "silent=false", "sync=false"], path)


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    sock = root / "raw.sock"
    media = root / "media.log"
    report = root / "probe.json"
    try:
        start([bin_dir / "test-source", sock], root / "source.log")
        wait_for(sock.exists)
        start([bin_dir / "preview", sock, "8554"], media)
        wait_for(lambda: "listening" in media.read_text())
        local = start([probe, "--socket", sock, "--seconds", "12", "--mode", "correctness",
                       "--queue", "3", "--kind", "mono"], report)
        time.sleep(.5)
        assert "constructed" not in media.read_text()
        a, b = root / "a.log", root / "b.log"
        first = watch(95, a)
        wait_for(lambda: a.exists() and a.read_text().count("chain   ") >= 4)
        second = watch(25, b)
        status = second.wait(timeout=6)
        assert status == 0 and first.poll() is None
        assert b.read_text().count("chain   ") == 25
        assert media.read_text().count("constructed") == 1 and "unprepared" not in media.read_text()
        status = first.wait(timeout=6)
        assert status == 0 and a.read_text().count("chain   ") == 95
        wait_for(lambda: "unprepared" in media.read_text())
        assert local.poll() is None
        print("viewers decoded 95 and 25 frames; shared factory lifecycle:", media.read_text(), flush=True)
        status = local.wait(timeout=15)
        assert status == 0, report.read_text()
        data = json.loads(report.read_text())
        print(json.dumps(data), flush=True)
        assert data["pass"] and data["frames"] >= 260
        assert data["observed_sequence_gaps"] == data["sequence_anomalies"] == data["pts_anomalies"] == 0
    finally:
        for proc in reversed(processes):
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=4)
