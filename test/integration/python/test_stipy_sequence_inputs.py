"""Local owner and Python reader lifetimes."""

from pathlib import Path
import runpy
from time import monotonic, sleep

import pytest


def test_lazy_sequence_inputs(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/loadSequenceShots.py"
    loaded = []
    original = sti.SequenceResult.loadShot

    def load(self, index):
        shot = original(self, index)
        assert shot.sid == self.shots[index]
        loaded.append(index)
        return shot

    monkeypatch.setattr(sti.SequenceResult, "loadShot", load)
    result = runpy.run_path(str(example))["main"]()
    assert loaded == [sti.SequenceIndex(i, 0) for i in range(7)]
    with pytest.raises(sti.ShotUnavailableError, match="index=0, repeat=1"):
        result.loadShot(sti.SequenceIndex(0, 1))


def test_reader_exception_and_cancel(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    device = sti.LocalDevice("CancelInputs", "localhost", 0, "root")
    scheduler = device.getEngineScheduler()
    manager = device.getPersistenceManager()
    plan = sti.Sequence()
    run = scheduler.addSequence(plan, plan.shotConfig.jobSourceID)
    live = manager.getSequenceResult(run.seqid)
    with pytest.raises(ValueError):
        with live.retainInputs():
            assert manager.sequenceRetentionUsage()["pendingRuns"] == 1
            scheduler.cancelSequence(run.seqid)
            raise ValueError("abandoned analysis")
    deadline = monotonic() + 5
    while manager.sequenceRetentionUsage()["pendingRuns"] and monotonic() < deadline:
        sleep(0.01)
    assert manager.sequenceRetentionUsage()["pendingRuns"] == 0
    assert manager.sequenceRetentionUsage()["retainedBytes"] == 0
    with pytest.raises(RuntimeError, match="expired"):
        live.retainInputs()


def test_delayed_reader_after_five_cancellations(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/loadSequenceShots.py"
    simulation = runpy.run_path(str(example))
    wait = simulation["wait_for"]
    device = simulation["Simulation"]("Delayed", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    channel = sti.RawEventTarget(device.getID(), 0)

    def timing():
        sti.setvar("x", 0.0)
        sti.event(channel, 10_000_000, sti.var("x"))

    plan = sti.makesequence(timing, [{"x": 1.0}])
    scheduler = device.getEngineScheduler()
    manager = device.getPersistenceManager()
    source = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, source)
    live = manager.getSequenceResult(run.seqid)
    with live.retainInputs():
        index, entry = next(iter(plan.sequenceTable.items()))
        shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
        wait(scheduler, parsed.pid)
        played = scheduler.play(parsed.pid, source)
        wait(scheduler, played.sid)
        wait(scheduler, run.seqid)
        for _ in range(5):
            later = scheduler.addSequence(sti.Sequence(), source)
            scheduler.cancelSequence(later.seqid)
            deadline = monotonic() + 5
            while scheduler.getStatus(later.seqid) != sti.EngineJobStatus.Canceled:
                assert monotonic() < deadline
                sleep(0.01)
        final = manager.getSequenceResult(run.seqid)
        assert final.shots[index] == played.sid
        assert final.loadShot(index).sid == live.loadShot(index).sid == played.sid
    assert manager.sequenceRetentionUsage()["pendingRuns"] == 0


def test_late_registration_with_six_live_runs(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    device = sti.LocalDevice("Late", "localhost", 0, "root")
    scheduler = device.getEngineScheduler()
    manager = device.getPersistenceManager()
    source = sti.Sequence().shotConfig.jobSourceID
    runs = []
    try:
        for _ in range(6):
            runs.append(scheduler.addSequence(sti.Sequence(), source))
        usage = manager.sequenceRetentionUsage()
        assert usage["pendingRuns"] == 6
        assert usage["rejectedRuns"] == 0
        first = manager.getSequenceResult(runs[0].seqid)
        assert first.seqid == runs[0].seqid
        with first.retainInputs():
            assert not first.inputError
    finally:
        for run in runs:
            scheduler.cancelSequence(run.seqid)
    deadline = monotonic() + 5
    while manager.sequenceRetentionUsage()["pendingRuns"] and monotonic() < deadline:
        sleep(0.01)
    assert manager.sequenceRetentionUsage()["pendingRuns"] == 0
