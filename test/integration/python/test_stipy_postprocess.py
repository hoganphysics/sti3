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
