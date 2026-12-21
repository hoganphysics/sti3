"""Local process supervision, using only simulated devices."""

import gc
import os
from pathlib import Path
from queue import Queue
import subprocess
import sys
import time
import weakref

import pytest


EXAMPLES = Path(__file__).resolve().parents[3] / "examples/python/postProcess"


def check_reaped(pid):
    if os.name == "posix":
        with pytest.raises(ChildProcessError):
            os.waitpid(pid, os.WNOHANG)
        with pytest.raises(ProcessLookupError):
            os.kill(pid, 0)


@pytest.mark.parametrize("image", [True, False], ids=["image", "binary"])
def test_isolated_unlimited_collection(stipy_modules, tmp_path, monkeypatch, image):
    """Saved camera data survives the first timeout and both queued reads."""
    monkeypatch.chdir(tmp_path)
    monkeypatch.syspath_prepend(str(EXAMPLES))
    from isolated_mean import main

    device = main(image=image)
    assert not device.pendingCollections()
    usage = device.getPersistenceManager().sequenceRetentionUsage()
    assert usage["pendingRuns"] == usage["retainedBytes"] == 0
    assert device.postProcessingState().run == 3


@pytest.fixture
def callbacks(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    monkeypatch.syspath_prepend(str(tmp_path))
    (tmp_path / "probe_analysis.py").write_text("""
import os
from pathlib import Path
import time

def probe(shot, options, canceled):
    with Path("calls").open("a") as log:
        print(os.getpid(), file=log)
    mode = options["mode"]
    if mode == "slow_exit":
        import atexit
        atexit.register(time.sleep, 60)
    if mode == "crash":
        os._exit(7)
    if mode == "exit":
        time.sleep(2)
        Path("late").touch()
    if mode == "hang":
        time.sleep(60)
    if mode in ("late", "grace"):
        while not canceled():
            time.sleep(.001)
        Path("observed").touch()
        if mode == "grace":
            while not Path("release").exists():
                time.sleep(.001)
        return {"stale": True}
    if mode == "peer":
        Path("peer").touch()
        while not Path("release").exists():
            time.sleep(.001)
    if mode in ("peer", "recover"):
        return {"sum": sum(shot["measurements"][0]["data"]["pixels"])}
    if mode == "mutate":
        options["config"]["x"] = 2
    return {"count": len(shot["measurements"][0]["data"])}
""")
    return "probe_analysis:probe"


def test_isolated_deadlines_and_recovery(stipy_modules, callbacks):
    from stipy.stidevicepy.python.isolated import run

    def invoke(mode):
        return run(callbacks, {"measurements": [{"data": b"pixels"}]},
                   {"mode": mode, "config": {"x": 1}}, 100, 5000, 300, lambda: False)

    with pytest.raises(RuntimeError, match="execution_timeout"):
        invoke("late")
    assert Path("observed").exists()
    with pytest.raises(RuntimeError, match="without reply"):
        invoke("crash")
    with pytest.raises(RuntimeError, match="mappingproxy"):
        invoke("mutate")
    assert invoke("slow_exit") == {"count": 6}
    assert invoke("success") == {"count": 6}
    pids = Path("calls").read_text().splitlines()
    assert len(set(pids)) == len(pids) == 5
    for pid in pids:
        check_reaped(int(pid))


def test_isolated_startup_failure(stipy_modules, callbacks):
    from stipy.stidevicepy.python.isolated import run

    Path("slow_import.py").write_text("import time\ntime.sleep(60)")
    with pytest.raises(RuntimeError, match="startup_timeout"):
        run("slow_import:probe", {}, {}, 5000, 100, 10, lambda: False)
    with pytest.raises(RuntimeError, match="AttributeError"):
        run("probe_analysis:missing", {}, {}, 5000, 5000, 10, lambda: False)
    assert not Path("calls").exists()


def test_isolated_registration_does_not_retain_device(stipy_modules, callbacks):
    sti, _ = stipy_modules
    device = sti.LocalDevice("Analysis", "localhost", 0, "root")
    for entry, timeout in [(callbacks, 0), ("__main__:probe", 10), ("bound.method", 10)]:
        with pytest.raises(ValueError):
            device.addIsolatedPostProcessingTarget("probe", entry, executionTimeoutMs=timeout)
    for name in ("first", "second"):
        device.addIsolatedPostProcessingTarget(name, callbacks, executionTimeoutMs=250)
    reference = weakref.ref(device)
    del device
    gc.collect()
    assert reference() is None


def _start_isolated(sti, callbacks, mode, workers=1):
    from sequence import Simulation, wait_for

    device = Simulation("Analysis", "localhost", 0, "root")
    device.setPostProcessingWorkers(workers)
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    timeout = 250 if mode in ("exit", "grace") else 60000
    device.addIsolatedPostProcessingTarget("probe", callbacks, executionTimeoutMs=timeout,
                                           graceMs=2000 if mode == "grace" else 50)
    channel = sti.RawEventTarget(device.getID(), 0)
    source = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "probe")

    def timing():
        sti.event(channel, 10_000_000, 1.0)
        for _ in range(workers):
            sti.postProcess(source, {"mode": mode})

    shot = sti.makeshot(timing)
    scheduler = device.getEngineScheduler()
    parsed = scheduler.parse(sti.LocalShot(shot.shotconfig(), shot.rootgroup()))
    wait_for(scheduler, parsed.pid)
    wait_for(scheduler, scheduler.play(parsed.pid, shot.shotconfig().jobSourceID).sid)
    deadline = time.monotonic() + 5
    while not Path("calls").exists() or Path("calls").read_text().count("\n") < workers:
        assert time.monotonic() < deadline
        time.sleep(.005)
    return device


def test_isolated_cancel_during_timeout_cleanup(stipy_modules, callbacks, monkeypatch):
    monkeypatch.syspath_prepend(str(EXAMPLES))
    device = _start_isolated(stipy_modules[0], callbacks, "grace")
    try:
        # The child signals only after observing the supervisor's timeout.
        deadline = time.monotonic() + 5
        while not Path("observed").exists():
            assert time.monotonic() < deadline
            time.sleep(.005)
        state = device.postProcessingState()
        assert state.phase == "isolated"
        assert state.cancellationRequested
        assert not device.cancelPostProcessing(state.run)
    finally:
        Path("release").touch()
        device.stopPostProcessing()
    check_reaped(int(Path("calls").read_text()))


def test_isolated_interpreter_exit(stipy_modules, callbacks, tmp_path):
    # Leave a live device at module scope without explicitly stopping it.
    env = dict(os.environ, TMPDIR=str(tmp_path), TEMP=str(tmp_path), TMP=str(tmp_path),
               PYTHONPATH=os.pathsep.join([str(EXAMPLES), str(Path(__file__).parent),
                                           *sys.path]))
    subprocess.run([sys.executable, "-B", "-c", f"""
import stipy
from test_stipy_isolated import _start_isolated
device = _start_isolated(stipy, {callbacks!r}, "exit")
assert device.postProcessingState().phase == "isolated"
"""], cwd=tmp_path, env=env, check=True, timeout=8)
    check_reaped(int(Path("calls").read_text()))
    assert not Path("late").exists()
    assert not list(tmp_path.glob("sti-analysis-*"))


@pytest.mark.parametrize("stop", [True, False])
@pytest.mark.parametrize("workers", [1, 4])
def test_isolated_shutdown_and_cancel(stipy_modules, callbacks, monkeypatch, stop, workers):
    monkeypatch.syspath_prepend(str(EXAMPLES))
    device = _start_isolated(stipy_modules[0], callbacks, "hang", workers)
    state = device.postProcessingState()
    assert state.phase == "isolated"
    start = time.monotonic()
    try:
        assert len(state.activeRuns) == workers
        if not stop:
            assert device.cancelPostProcessing(state.run)
            while len(device.postProcessingState().activeRuns) == workers:
                assert time.monotonic() - start < 3
                time.sleep(.005)
            remaining = device.postProcessingState().activeRuns
            assert len(remaining) == workers - 1
            assert all(r.run != state.run and not r.cancellationRequested for r in remaining)
    finally:
        device.stopPostProcessing()
    assert device.postProcessingState().stopped
    assert time.monotonic() - start < 3
    for pid in Path("calls").read_text().splitlines():
        check_reaped(int(pid))


@pytest.mark.parametrize("workers", [1, 4])
def test_mixed_shot_workers(stipy_modules, callbacks, monkeypatch, workers):
    """Keep the child timeout, its peers and their preview identities independent."""
    monkeypatch.syspath_prepend(str(EXAMPLES))
    from sequence import wait_for

    sti, _ = stipy_modules

    class Camera(sti.LocalDevice):
        def readChannel(self, channel, value):
            return sti.Image(sti.BinaryData(bytes([1, 9, 5, 3])), width=2, height=2)

    device = Camera("Camera", "localhost", 0, "root")
    device.setPostProcessingWorkers(workers)
    device.addInputChannel(0, sti.MixedValueType.Image, "camera")
    device.addIsolatedPostProcessingTarget("slow", callbacks, executionTimeoutMs=200, graceMs=5000)
    device.addIsolatedPostProcessingTarget("fast", callbacks, executionTimeoutMs=15000)
    device.addPostProcessingTarget("ordinary", lambda shot, options: {"parent": os.getpid()})
    previews = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.AnalysisPreview, device.getID(), "preview", previews.put)
    incarnation, floor = device.getAnalysisCursor()
    channel = sti.RawEventTarget(device.getID(), 0)
    owner = sti.RawEventTargetDevice(device.getID())
    slow, fast, ordinary = (sti.postTarget(owner, name) for name in ("slow", "fast", "ordinary"))

    def timing():
        sti.meas(channel, 10_000_000)
        sti.postProcess(slow, {"mode": "grace"}, key="timeout")
        sti.postProcess(fast, {"mode": "peer"}, key="peer")
        sti.postProcess(ordinary, key="ordinary")
        sti.postProcess(fast, {"mode": "recover"}, key="recover")

    def wait_marker(name):
        deadline = time.monotonic() + 8
        while not Path(name).exists():
            assert time.monotonic() < deadline, name
            time.sleep(.005)

    try:
        shot = sti.makeshot(timing)
        scheduler = device.getEngineScheduler()
        parsed = scheduler.parse(sti.LocalShot(shot.shotconfig(), shot.rootgroup()))
        wait_for(scheduler, parsed.pid)
        sid = scheduler.play(parsed.pid, shot.shotconfig().jobSourceID).sid
        wait_for(scheduler, sid)
        wait_marker("observed")
        if workers == 4:
            wait_marker("peer")
        state = device.postProcessingState()
        expired, = [r for r in state.activeRuns if r.cancellationRequested]
        assert expired.phase == "isolated" and not expired.stalled
        assert not device.cancelPostProcessing(expired.run)
        events = []
        if workers == 4:
            assert any(r.phase == "isolated" and not r.cancellationRequested for r in state.activeRuns)
            events.append(previews.get(timeout=3))
            assert events[0].key in ("ordinary", "recover")
        else:
            assert state.queueDepth == 3
        Path("release").touch()
        events.extend(previews.get(timeout=8) for _ in range(4 - len(events)))
        assert all(e.shot == sid and e.targetDevice == device.getID() and not e.diagnostic
                   and e.incarnation == incarnation and e.order > floor for e in events)
        assert len({e.order for e in events}) == 1
        assert len({e.state.requestId for e in events}) == 4
        results = {e.key: e.state for e in events}
        if workers == 1:
            assert list(results) == ["timeout", "peer", "ordinary", "recover"]
        assert results["timeout"].errorMessage == "execution_timeout"
        assert results["ordinary"].results == {"parent": os.getpid()}
        assert results["peer"].results == results["recover"].results == {"sum": 18}
    finally:
        Path("release").touch()
        start = time.monotonic()
        device.stopPostProcessing()
        assert time.monotonic() - start < 3
    assert not device.postProcessingState().activeRuns
    pids = Path("calls").read_text().splitlines()
    assert len(pids) == 3
    for pid in pids:
        check_reaped(int(pid))
