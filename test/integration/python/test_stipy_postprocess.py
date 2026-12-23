"""Post-processing declaration metadata stays separate from callback options."""


def test_repeated_postprocess_labels_and_options(stipy_modules):
    stipy, _ = stipy_modules
    target = stipy.postTarget("Analysis", "fit")
    options = {"roi": [1, 2], "scale": 0.125, "key": "callback option"}

    def shotmaker():
        stipy.postProcess(target, options, key="same")
        stipy.postProcess(target, options, key="same")

    shot = stipy.makeshot(shotmaker)
    shot.postProcess(target, options)
    group = shot.rootgroup()
    group.postProcess(target, options, key="last")
    requests = group.postProcessRequests()
    assert [r.key for r in requests] == ["same", "same", "", "last"]
    assert all(r.options() == options for r in requests)
    assert all(r.ordinal is None and not r.requestId for r in requests)


def test_local_postprocessing_limits(stipy_modules):
    import pytest

    _, native = stipy_modules
    device = native.LocalDevice("Analysis", "localhost", 0, "root")
    before = device.postProcessingState()
    assert (before.capacity, before.fetchTimeoutMs, before.fitTimeoutMs) == (64, 30000, 300000)
    device.configurePostProcessing(capacity=2, fetchTimeoutMs=250, fitTimeoutMs=1500)
    state = device.postProcessingState()
    assert (state.capacity, state.fetchTimeoutMs, state.fitTimeoutMs) == (2, 250, 1500)
    assert state.phase == "idle"
    assert state.queueDepth == state.elapsedMs == state.outstandingRoutes == state.records == 0
    assert not (state.stalled or state.stopped or state.cancellationRequested)
    assert not device.cancelPostProcessing(state.run)
    with pytest.raises(ValueError):
        device.configurePostProcessing(1, 100, 0)


def test_worker_configuration(stipy_modules):
    import pytest

    _, native = stipy_modules
    device = native.LocalDevice("Analysis", "localhost", 0, "root")
    assert device.postProcessingState().workers == 1
    for bad in [True, False, 2.5, "4", None]:
        with pytest.raises(TypeError):
            device.setPostProcessingWorkers(bad)
    for bad in [-1, 0, 65, 2**100]:
        with pytest.raises(ValueError):
            device.setPostProcessingWorkers(bad)
    device.setPostProcessingWorkers(n=4)
    assert device.postProcessingState().workers == 4
    assert device.postProcessingState().activeRuns == []
    device.addPostProcessingSequenceTarget("summary", lambda *args: {})
    with pytest.raises(RuntimeError):
        device.setPostProcessingWorkers(2)


def test_same_shot_worker_overlap(stipy_modules, tmp_path, monkeypatch):
    import runpy
    from pathlib import Path
    from queue import Queue
    from threading import Barrier
    from weakref import ref

    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    simulation = runpy.run_path(str(example))
    wait_for = simulation["wait_for"]
    device = simulation["Simulation"]("Analysis", "localhost", 0, "root")
    device.setPostProcessingWorkers(4)
    channel = sti.RawEventTarget(device.getID(), 0)
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    target = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")
    barrier = Barrier(4, timeout=5)
    completed = Queue()

    owner = ref(device)

    def analyze(shot, options):
        state = owner().postProcessingState()
        barrier.wait()
        completed.put((state.run, options["index"], state.phase))
        return {"mean": options["index"]}

    device.addPostProcessingTarget("mean", analyze)

    def timing():
        sti.event(channel, 10_000_000, 1.0)
        for index in range(4):
            sti.postProcess(target, {"index": index}, key="same")

    shot = sti.makeshot(timing)
    scheduler = device.getEngineScheduler()
    parsed = scheduler.parse(sti.LocalShot(shot.shotconfig(), shot.rootgroup()))
    wait_for(scheduler, parsed.pid)
    wait_for(scheduler, scheduler.play(parsed.pid, shot.shotconfig().jobSourceID).sid)
    results = [completed.get(timeout=8) for _ in range(4)]
    assert len({run for run, _, _ in results}) == 4
    assert sorted(index for _, index, _ in results) == list(range(4))
    assert all(phase == "fit" for _, _, phase in results)
