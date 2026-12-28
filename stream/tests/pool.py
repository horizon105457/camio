"""Compare loopback preview loads. Build preview, test-source, slow-reader and holder before running."""
import contextlib
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time

binaries, probe = (Path(v).resolve() for v in sys.argv[1:3])
mode = sys.argv[3] if len(sys.argv) > 3 else "latest"
assert mode in ("hold", "block", "latest")
capacity = 8


def until(check, timeout=5):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() > deadline:
            raise RuntimeError(f"timeout on check at line {check.__code__.co_firstlineno}")
        time.sleep(.02)


def end(proc):
    if proc.poll() is None:
        proc.terminate()
        proc.wait(timeout=5)


def run_case(root, viewers):
    root.mkdir()
    sock = root / "raw"
    trace = root / "source"
    media = root / "preview"

    with contextlib.ExitStack() as cleanup:
        def start(args, log):
            with log.open("wb") as output:
                env = dict(os.environ, CAMIO_POOL_TRACE="1")
                if args[0] == binaries / "preview":
                    env["G_MESSAGES_DEBUG"] = "all"
                proc = subprocess.Popen(args, stdout=output, env=env)
            cleanup.callback(end, proc)
            return proc

        def ticks():
            return [tuple(map(int, line.split()[1:])) for line in trace.read_text().splitlines()
                    if line.startswith("tick ") and len(line.split()) == 4]

        def measure(label, seconds):
            output = root / label
            p = start([probe, "--socket", sock, "--kind", "mono", "--mode", "correctness",
                       "--seconds", str(seconds), "--queue", "3"], output)
            status = p.wait(timeout=seconds + 4)
            assert status == 0, output.read_text()
            data = json.loads(output.read_text())
            rows = [r for r in ticks() if data["first_sequence"] <= r[0] <= data["last_sequence"]]
            assert rows and data["pass"] and not data["pts_anomalies"] and not data["sequence_anomalies"]
            busy = [r[1] for r in rows]
            return dict(frames=data["frames"], gaps=data["observed_sequence_gaps"],
                        epoch=data["epoch"], p95=data["latency_p95_ms"], p99=data["latency_p99_ms"],
                        busy_median=statistics.median(busy), busy_max=max(busy),
                        misses=rows[-1][2] - rows[0][2])

        source = start([binaries / "test-source", sock, str(capacity)], trace)
        until(lambda: sock.exists() and len(ticks()) >= 5)
        start([binaries / "preview", sock, "8554"], media)
        until(lambda: "listening" in media.read_text())
        watches = []
        for i in range(viewers):
            path = root / f"view-{i}"
            # identity emits a chain message for each decoded frame; no pixel data is stored.
            proc = start(["gst-launch-1.0", "-v", "rtspsrc",
                          "location=rtsp://127.0.0.1:8554/front/preview", "protocols=tcp",
                          "latency=50", "!", "rtph264depay", "!", "h264parse", "!",
                          "avdec_h264", "!", "identity", "silent=false", "!", "fakesink",
                          "sync=false"], path)
            until(lambda: path.read_text().count("chain   ") >= 2)
            watches.append((proc, path))
        base = measure("baseline", 3)
        if mode != "hold":
            slow_log = root / "slow"
            reader = start([binaries / "slow-reader", sock, mode], slow_log)
            until(lambda: len(slow_log.read_text().splitlines()) >= 5)
            loaded = measure("queue", 6)
            assert reader.poll() is None
            end(reader)
            time.sleep(.4)
            recovered = measure("recovered", 3)
            assert base["epoch"] == loaded["epoch"] == recovered["epoch"]
            assert recovered["gaps"] == recovered["misses"] == 0
            assert recovered["busy_median"] <= base["busy_median"] + 1
            assert media.read_text().count("constructed") == int(viewers > 0)
            for proc, path in watches:
                assert proc.poll() is None and path.read_text().count("chain   ") > 10
            rows = [list(map(int, line.split())) for line in slow_log.read_text().splitlines()]
            slow_gaps = rows[-1][0] - rows[0][0] + 1 - len(rows)
            if mode == "latest":
                assert slow_gaps > 0, "slow reader must actually skip old frames"
                assert loaded["gaps"] == loaded["misses"] == 0, loaded
                assert loaded["frames"] >= 6 * 25 * .9, loaded
                assert loaded["busy_max"] < capacity, loaded
            end(source)
            assert "final allocations=8 occupied=0" in trace.read_text()
            return dict(mode=mode, viewers=viewers, baseline=base, queue=loaded,
                        recovered=recovered, slow_samples=len(rows),
                        slow_seq_gaps=slow_gaps,
                        slow_median_ms=statistics.median(row[1] for row in rows)/1000)
        slow = start([binaries / "holder", sock, "3"], root / "slow")
        until(lambda: "held 3" in (root / "slow").read_text())
        loaded = measure("held", 6)
        assert slow.poll() is None
        end(slow)
        time.sleep(.4)
        recovered = measure("recovered", 3)
        for proc, path in watches:
            assert proc.poll() is None and path.read_text().count("chain   ") >= 100
        assert media.read_text().count("constructed") == int(viewers > 0)
        assert base["epoch"] == loaded["epoch"] == recovered["epoch"]
        assert loaded["busy_median"] >= base["busy_median"] + 2
        assert recovered["busy_median"] <= base["busy_median"] + 1
        for row in (base, loaded, recovered):
            assert row["busy_max"] <= capacity and row["misses"] == row["gaps"] == 0
        # Force exhaustion separately; verify recovery without restarting the publisher.
        uninterrupted = root / "continuous"
        observer = start([probe, "--socket", sock, "--kind", "mono", "--mode", "correctness",
                          "--seconds", "4", "--queue", "3"], uninterrupted)
        time.sleep(.5)
        blocker = start([binaries / "holder", sock, str(capacity)], root / "blocker")
        until(lambda: ticks()[-1][2] >= 4)
        exhausted = ticks()[-1]
        assert exhausted[1] == capacity
        end(blocker)
        time.sleep(.4)
        resumed = measure("resumed", 2)
        assert resumed["epoch"] == base["epoch"] and resumed["frames"] >= 45
        assert resumed["misses"] == resumed["gaps"] == 0
        status = observer.wait(timeout=4)
        assert status == 0
        continuous = json.loads(uninterrupted.read_text())
        final_misses = ticks()[-1][2]
        assert continuous["first_sequence"] < exhausted[0] < continuous["last_sequence"]
        assert continuous["epoch"] == base["epoch"] and continuous["pass"]
        assert continuous["observed_sequence_gaps"] == final_misses
        end(source)
        assert "final allocations=8 occupied=0" in trace.read_text(), trace.read_text()[-200:]
        return dict(viewers=viewers, baseline=base, held=loaded, recovered=recovered,
                    saturated=exhausted, resumed=resumed, continuous_gaps=final_misses)


with tempfile.TemporaryDirectory() as tmp:
    for n in (0, 1, 2):
        print(json.dumps(run_case(Path(tmp) / str(n), n)), flush=True)
