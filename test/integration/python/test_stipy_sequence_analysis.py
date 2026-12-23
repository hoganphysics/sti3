"""Local sequence processing. No name service or hardware required."""

from pathlib import Path
from queue import Queue
import runpy

import pytest


def test_sequence_analysis_three_points(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    runpy.run_path(str(example), run_name="__main__")


def test_sequence_analysis_typed_options_discovery_and_failures(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    device = sti.LocalDevice("Analysis", "localhost", 0, "root")
    scheduler = device.getEngineScheduler()
    completed = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "results", completed.put
    )
    calls = []

    def summarize(sequence, options, rows):
        assert isinstance(sequence, sti.SequenceResult)
        assert sequence.finalized and not sequence.canceled and not sequence.shots
        assert rows is None
        calls.append(options)
        if options.get("raise"):
            raise ValueError("simulated failure")
        return {"number": len(calls)}

    device.addPostProcessingSequenceTarget("summary", summarize, "count").addOption("x", "axis")
    info, = device.getPostProcessingSequenceTargets()
    assert (info.name, info.description, info.options[0].name) == ("summary", "count", "x")
    assert device.getPostProcessingTargets() == []
    target = sti.postTarget("Analysis", "summary")
    explicit = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "summary")
    empty = sti.makesequence(lambda: None, [])
    empty.postProcessSequence(target, {"x": 1}, key="same")
    empty.postProcessSequence(target, {"x": True}, key="same")
    with pytest.raises(ValueError, match="same"):
        scheduler.addSequence(empty, empty.shotConfig.jobSourceID)

    plan = sti.makesequence(lambda: None, [])
    options = {"x": {"a": 1, "b": [1, 2]}}
    plan.postProcessSequence(target, options)
    options["x"]["b"].clear()
    plan.postProcessSequence(explicit, {"x": {"b": [1, 2], "a": 1}})
    plan.postProcessSequence(target, {"x": {"a": 1, "b": [2, 1]}})
    plan.postProcessSequence(target, {"raise": True})
    for key in ("left", "left", "right"):
        plan.postProcessSequence(target, key=key)
    for value in (True, 1, 1.0, [], {}):
        plan.postProcessSequence(target, {"x": value})

    run = scheduler.addSequence(plan, plan.shotConfig.jobSourceID)
    messages = [completed.get(timeout=5) for _ in range(10)]
    assert len({m.requestId for m in messages}) == 10
    assert all(m.seqid == run.seqid and m.targetName == "summary" for m in messages)
    assert messages[2].status == sti.PostProcessingStatus.Failed
    assert "simulated failure" in messages[2].errorMessage
    assert [m.key for m in messages[3:5]] == ["left", "right"]
    assert messages[-1].results == {"number": 10}
    assert [c["x"]["b"] for c in calls[:2]] == [[1, 2], [2, 1]]
    assert [type(c["x"]) for c in calls[5:]] == [bool, int, float, list, dict]


def test_sequence_analysis_result_conversion_is_atomic(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    device = sti.LocalDevice("Analysis", "localhost", 0, "root")
    scheduler = device.getEngineScheduler()
    completed = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "results", completed.put
    )
    invalid = {
        "above": ({"n": 2**31}, "32-bit"),
        "below": ({"n": -(2**31) - 1}, "32-bit"),
        "large": ({"n": 2**40}, "32-bit"),
        "huge": ({"values": [2**100]}, "32-bit"),
        "scalar": ({"mean": object()}, "mean"),
        "list": ({"values": [1.25, object(), 2.5]}, "values[1]"),
        "mapping": ({"fit": {"mean": 0.125}}, "fit"),
        "key": ({1: "bad"}, "string"),
    }
    outputs = {key: {"partial": 1, **values} for key, (values, _) in invalid.items()}
    outputs["last"] = {
        "low": -(2**31), "high": 2**31 - 1,
        "values": [1.25, True, None, "μ", [], [0, 2.5]],
    }

    def summarize(sequence, options, rows):
        return outputs[options["case"]]

    device.addPostProcessingSequenceTarget("summary", summarize)
    plan = sti.makesequence(lambda: None, [])
    for key in outputs:
        plan.postProcessSequence(sti.postTarget("Analysis", "summary"), {"case": key}, key=key)
    scheduler.addSequence(plan, plan.shotConfig.jobSourceID)
    for key, (_, diagnostic) in invalid.items():
        message = completed.get(timeout=5)
        assert message.key == key
        assert message.status == sti.PostProcessingStatus.Failed
        assert diagnostic in message.errorMessage
        assert message.results == {}
    last = completed.get(timeout=5)
    assert last.key == "last"
    assert last.status == sti.PostProcessingStatus.Success
    assert last.results == outputs["last"]
    assert last.results["values"][1] is True
    assert type(last.results["values"][5][0]) is int


def test_delayed_atom_scan_display(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    folder = Path(__file__).resolve().parents[3] / "examples/python/postProcess"
    monkeypatch.syspath_prepend(str(folder))
    runpy.run_path(str(folder / "atomScan.py"), run_name="__main__")


def test_partner_preview_two_roi_keys(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    folder = Path(__file__).resolve().parents[3] / "examples/python/postProcess"
    monkeypatch.syspath_prepend(str(folder))
    runpy.run_path(str(folder / "partners.py"), run_name="__main__")


def test_collection_example(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    folder = Path(__file__).resolve().parents[3] / "examples/python/postProcess"
    monkeypatch.syspath_prepend(str(folder))
    runpy.run_path(str(folder / "collection.py"), run_name="__main__")


def test_standalone_shot_uses_same_typed_options(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    simulation = runpy.run_path(str(example))
    wait_for = simulation["wait_for"]
    device = simulation["Simulation"]("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    channel = sti.RawEventTarget(device.getID(), 0)
    source = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")
    received = Queue()

    def analyze(shot, options):
        received.put((shot.sequenceEntry, options))
        return {}

    def timing():
        sti.event(channel, 10_000_000, 1.0)
        sti.postProcess(source, {"config": {"scale": 3}, "empty": []})

    device.addPostProcessingTarget("mean", analyze)
    shot = sti.makeshot(timing)
    scheduler = device.getEngineScheduler()
    parsed = scheduler.parse(sti.LocalShot(shot.shotconfig(), shot.rootgroup()))
    wait_for(scheduler, parsed.pid)
    wait_for(scheduler, scheduler.play(parsed.pid, shot.shotconfig().jobSourceID).sid)
    assert received.get(timeout=5) == (None, {"config": {"scale": 3}, "empty": []})


def test_collection_independent_waits_and_late_declarations(stipy_modules, tmp_path, monkeypatch):
    from threading import Event

    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    simulation = runpy.run_path(str(example))
    wait_for = simulation["wait_for"]
    device = simulation["Simulation"]("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    channel = sti.RawEventTarget(device.getID(), 0)
    scheduler = device.getEngineScheduler()
    source = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")
    final = sti.postTarget("Analysis", "summary")
    completed = Queue()
    release = Event()
    seen = {}
    shots = []
    received = []
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "results", completed.put
    )

    def analyze(shot, options):
        shots.append(shot.sid)
        received.append(options)
        assert release.wait(10)
        return {"value": len(shots)}

    def summarize(sequence, options, rows):
        name = options["name"]
        assert name not in seen
        seen[name] = rows
        return {"name": name}

    device.addPostProcessingTarget("mean", analyze)
    device.addPostProcessingSequenceTarget("summary", summarize)

    def timing():
        sti.event(channel, 10_000_000, 1.0)

    def run(points, requests):
        plan = sti.makesequence(timing, [{} for _ in range(points)])
        for name, target, wait in requests:
            plan.postProcessSequence(final, {"name": name}, collect=target, wait=wait, key=name)
        owner = plan.shotConfig.jobSourceID
        run = scheduler.addSequence(plan, owner)
        for index, entry in plan.sequenceTable.items():
            options = {"typed": [True, 1, 1.0, [], {}], "config": {"scale": 3, "legacy": (1, [2, (3,)])},
                       "empty": [], "legacy": (1, 2), "fallback": sti.MixedValue(7)}

            def declare():
                timing()
                if index.index == 0:
                    for _ in range(2):
                        sti.postProcess(source, options, key="pair")

            shot = sti.makeshot(declare, entry.overwritten, sti.ShotType.SequenceEntry)
            if index.index == 0:
                for _ in range(2):
                    shot.postProcess(source, options)
                options["typed"].clear()
            else:
                shot.rootgroup().postProcessSequence(final, {"name": "late"}, collect=source)
            local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
            parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
            wait_for(scheduler, parsed.pid)
            wait_for(scheduler, scheduler.play(parsed.pid, owner).sid)
        return run.seqid

    try:
        seqid = run(2, [("cancel", source, None), ("now", source, 0),
                        ("short", source, 0.1), ("long", source, 8),
                        ("wrong", sti.postTarget("Elsewhere", "mean"), None)])
        messages = [completed.get(timeout=5) for _ in range(3)]
        assert {m.key for m in messages} == {"now", "short", "wrong"}
        assert "same local device" in next(m for m in messages if m.key == "wrong").errorMessage
        for name in ("now", "short"):
            assert [m.status for m in seen[name][0].matches] == ["timeout"] * 4
            assert seen[name][1].reason == "missing"
        pending = device.pendingCollections()
        assert len(pending) == 3
        assert all(p.pending == 4 and p.seqid == seqid for p in pending)
        assert device.cancelCollection(seqid, "sequence-1")
        assert not device.cancelCollection(seqid, "sequence-1")
        canceled = completed.get(timeout=5)
        assert canceled.key == "cancel" and canceled.status == sti.PostProcessingStatus.Failed
        assert canceled.errorMessage == "Sequence collection canceled"
        later = run(0, [("later", source, None)])
        assert completed.get(timeout=5).seqid == later
        assert seen["later"] == []
    finally:
        release.set()

    messages = [completed.get(timeout=5) for _ in range(2)]
    assert {m.results["name"] for m in messages} == {"long", "late"}
    assert len(shots) == 4 and device.pendingCollections() == []
    for name in ("long", "late"):
        first, second = seen[name]
        assert first.shotID == shots[0] and first.outcome.save == sti.SequenceSave.Saved
        assert [m.key for m in first.matches] == ["pair", "pair", None, None]
        assert [m.result["value"] for m in first.matches] == [1, 2, 3, 4]
        assert len({m.requestId for m in first.matches}) == 4
        assert [type(x) for x in first.matches[0].options["typed"]] == [bool, int, float, list, dict]
        assert received == [match.options for match in first.matches]
        for actual, match in zip(received, first.matches):
            assert [type(x) for x in actual["typed"]] == [bool, int, float, list, dict]
            assert match.options["fallback"] == 7
            assert match.options["config"] == {"scale": 3, "legacy": [1, [2, [3]]]}
            assert match.options["empty"] == []
            assert match.options["legacy"] == [1, 2]
        assert second.reason == "missing" and second.matches == []
    assert all(m.status == "timeout" for m in seen["now"][0].matches)
    assert completed.empty()
    usage = device.getPersistenceManager().sequenceRetentionUsage()
    assert usage["pendingRuns"] == usage["retainedBytes"] == 0


def test_collection_canceled_entries_without_shots(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    device = sti.LocalDevice("Analysis", "localhost", 0, "root")
    scheduler = device.getEngineScheduler()
    completed = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "results", completed.put
    )
    seen = []

    def summarize(sequence, options, rows):
        seen.append((sequence.canceled, rows))
        return {}

    device.addPostProcessingSequenceTarget("summary", summarize)
    plan = sti.makesequence(lambda: None, [{}, {}])
    plan.postProcessSequence(sti.postTarget("Analysis", "summary"),
                             collect=sti.postTarget("Analysis", "mean"))
    run = scheduler.addSequence(plan, plan.shotConfig.jobSourceID)
    scheduler.cancelSequence(run.seqid)
    assert completed.get(timeout=5).status == sti.PostProcessingStatus.Success
    (canceled, rows), = seen
    assert canceled and len(rows) == 2
    for row in rows:
        assert row.outcome.execution == sti.SequenceExecution.Canceled
        assert row.shotID is None and not row.matches and row.reason == "skipped"


@pytest.mark.parametrize("wait", [-1, float("inf"), float("nan")])
def test_collection_invalid_wait(stipy_modules, wait):
    sti, _ = stipy_modules
    plan = sti.makesequence(lambda: None, [])
    with pytest.raises(ValueError, match="wait"):
        plan.postProcessSequence(sti.postTarget("Analysis", "summary"),
                                 collect=sti.postTarget("Analysis", "mean"), wait=wait)


def test_progress_while_shot_analysis_is_blocked(stipy_modules, tmp_path, monkeypatch, capfd):
    from threading import Event

    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    simulation = runpy.run_path(str(example))
    device = simulation["Simulation"]("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    scheduler = device.getEngineScheduler()
    channel = sti.RawEventTarget(device.getID(), 0)
    source = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")
    target = sti.postTarget("Analysis", "summary")
    release = Event()
    membership = Queue()
    progress = Queue()
    completed = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "results", completed.put
    )

    previews = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.AnalysisPreview, device.getID(), "preview", previews.put
    )

    def analyze(shot, options):
        membership.put(shot.sequenceEntry)
        assert release.wait(15)
        return {"mean": 2.5}

    def update(event, options):
        progress.put((event, options["label"]))
        if event.finished == 1 and options["label"] == "live":
            raise ValueError("simulated progress failure")

    def summarize(sequence, options, rows):
        assert sequence.finalized and len(sequence.outcomes) == 3
        if options["label"] == "collect":
            assert [row.matches[0].result["mean"] for row in rows] == [2.5] * 3
        return {"label": options["label"]}

    device.addPostProcessingTarget("mean", analyze)
    device.addPostProcessingSequenceTarget("summary", summarize, onEntry=update)
    device.addPostProcessingSequenceTarget("quiet", summarize)

    def timing():
        sti.event(channel, 10_000_000, 1.0)
        sti.postProcess(source)
        sti.postProcessSequence(target, {"label": "live"})

    plan = sti.makesequence(timing, [{}, {}, {}])
    plan.postProcessSequence(target, {"label": "live"})
    plan.postProcessSequence(target, {"label": "collect"}, collect=source)
    plan.postProcessSequence(sti.postTarget("Analysis", "quiet"), {"label": "quiet"})
    owner = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, owner)
    shots = {}
    try:
        for index, entry in plan.sequenceTable.items():
            shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
            local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
            parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
            simulation["wait_for"](scheduler, parsed.pid)
            shots[index] = scheduler.play(parsed.pid, owner).sid
            simulation["wait_for"](scheduler, shots[index])
            if len(shots) == 1:
                assert membership.get(timeout=5) == sti.SequenceEntryID(run.seqid, index)

        events = [progress.get(timeout=5) for _ in range(6)]
        assert "simulated progress failure" in capfd.readouterr().err
        assert membership.empty()
        messages = [completed.get(timeout=5) for _ in range(2)]
        observed = []
        while not observed or observed[-1].state.collection != "waiting":
            observed.append(previews.get(timeout=5))
        assert all(m.targetDevice == device.getID() and m.state.seqid == run.seqid
                   and not m.diagnostic for m in observed)
        assert len({m.order for m in observed}) == 1
        pending = observed[-1].state
        assert pending.finished == pending.total == 3
        assert pending.run == "completed" and pending.analysis == "pending"
        assert {m.results["label"] for m in messages} == {"live", "quiet"}
    finally:
        release.set()
    messages.append(completed.get(timeout=5))
    assert messages[-1].results == {"label": "collect"}
    assert progress.empty() and completed.empty()
    for message in messages:
        label = message.results["label"]
        updates = [event for event, name in events if name == label]
        if label == "quiet":
            assert not updates
            continue
        assert [e.finished for e in updates] == [1, 2, 3]
        assert [e.index for e in updates] == list(shots)
        for event in updates:
            assert event.seqid == run.seqid and event.requestId == message.requestId
            assert event.shotID == shots[event.index] and event.total == 3
            assert event.entryStatus == sti.SequenceExecution.Completed
            assert event.saveStatus == sti.SequenceSave.Saved


@pytest.mark.parametrize("attached", [False, True])
def test_progress_late_registration_open_and_cancel(stipy_modules, tmp_path, monkeypatch, attached):
    from threading import Event
    from time import monotonic, sleep

    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    simulation = runpy.run_path(str(example))
    device = simulation["Simulation"]("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    scheduler = device.getEngineScheduler()
    target = sti.postTarget("Analysis", "summary")
    progress = Queue()
    finals = Queue()
    release = Event()

    def update(event, options):
        progress.put((options["label"], event))
        if event.finished == 3:
            release.wait(15)

    def summarize(sequence, options, rows):
        finals.put((options["label"], sequence))
        return {}

    device.addPostProcessingSequenceTarget("summary", summarize, onEntry=update)

    def timing():
        sti.event(sti.RawEventTarget(device.getID(), 0), 10_000_000, 1.0)
        sti.postProcessSequence(target, {"label": "late"})

    def invalid():
        sti.event(sti.RawEventTarget(device.getID(), 99), 10_000_000, 1.0)
        sti.postProcessSequence(target, {"label": "ignored"})

    plan = sti.makesequence(timing, [{}, {}, {}])
    plan.type = sti.SequenceType.Open
    expected = {"late"}
    if attached:
        plan.postProcessSequence(target, {"label": "attached"})
        expected.add("attached")
    owner = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, owner)
    first, second, third = plan.sequenceTable

    def parse(fn, index):
        shot = sti.makeshot(fn, plan.sequenceTable[index].overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        return scheduler.parse(local, sti.SequenceEntryID(run.seqid, index)).pid

    rejected = parse(invalid, first)
    deadline = monotonic() + 5
    while scheduler.getStatus(rejected) != sti.EngineJobStatus.Canceled:
        assert monotonic() < deadline
        sleep(0.01)
    if attached:
        label, failed = progress.get(timeout=5)
        assert label == "attached" and failed.index == first and failed.finished == 1
        assert failed.entryStatus == sti.SequenceExecution.ParseFailed
        assert failed.saveStatus == sti.SequenceSave.NotAttempted and failed.shotID is None
        assert failed.total is None
    pid = parse(timing, second)
    simulation["wait_for"](scheduler, pid)
    simulation["wait_for"](scheduler, scheduler.play(pid, owner).sid)
    updates = dict(progress.get(timeout=5) for _ in expected)
    assert set(updates) == expected
    for event in updates.values():
        assert event.finished == 2 and event.total is None and event.index == second

    try:
        scheduler.cancelSequence(run.seqid)
        scheduler.cancelSequence(run.seqid)
        first_cancel = progress.get(timeout=5)
        # Final callbacks can finish while the progress worker is still occupied.
        snapshots = dict(finals.get(timeout=5) for _ in expected)
        assert set(snapshots) == expected
        for snapshot in snapshots.values():
            assert snapshot.canceled and len(snapshot.outcomes) == 3
            assert snapshot.outcomes[first].execution == sti.SequenceExecution.ParseFailed
    finally:
        release.set()
    canceled = dict([first_cancel])
    if attached:
        canceled.update([progress.get(timeout=5)])
    assert canceled.keys() == updates.keys()
    for label, event in canceled.items():
        assert event.requestId == updates[label].requestId
        assert event.index == third and event.finished == event.total == 3
        assert event.entryStatus == sti.SequenceExecution.Canceled
        assert event.saveStatus == sti.SequenceSave.NotAttempted and event.shotID is None
    assert progress.empty()


@pytest.mark.parametrize("mode", ["off", "initial", "delayed", "deadline"])
def test_completed_run_while_final_worker_busy(stipy_modules, tmp_path, monkeypatch, mode):
    from threading import Event

    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    example = Path(__file__).resolve().parents[3] / "examples/python/postProcess/sequence.py"
    simulation = runpy.run_path(str(example))
    wait_for = simulation["wait_for"]
    device = simulation["Simulation"]("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    scheduler = device.getEngineScheduler()
    updates = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequenceAnalysisUpdate, device.getID(), "display", updates.put
    )
    entered, release = Event(), Event()
    calls = []
    shot_settled = Event()
    release_shot = Event()
    source_target = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")

    def mean(shot, options):
        assert release_shot.wait(15)
        return {"mean": 7}

    device.addPostProcessingTarget("mean", mean)

    # The single shot worker dispatches the mean before starting this target.
    def barrier(shot, options):
        shot_settled.set()
        return {}

    device.addPostProcessingTarget("barrier", barrier)
    after_mean = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "barrier")

    def summary(sequence, options, rows):
        calls.append(sequence.seqid)
        if options["hold"]:
            entered.set()
            assert release.wait(20)
        elif mode != "off":
            match, = rows[0].matches
            if mode == "deadline":
                assert match.status == "timeout" and match.result is None
            else:
                assert match.status == "ok" and match.result == {"mean": 7}
        return {"points": len(sequence.sequence.sequenceTable)}

    device.addPostProcessingSequenceTarget("summary", summary)

    def scan(hold):
        collect = not hold and mode != "off"

        def timing():
            sti.setvar("x", 0.0)
            sti.event(sti.RawEventTarget(device.getID(), 0), 10_000_000, 1.0)
            if collect:
                sti.postProcess(source_target, {})
                sti.postProcess(after_mean, {})

        plan = sti.makesequence(timing, [{"x": 1.0}])
        if collect and mode == "initial":
            plan.type = sti.SequenceType.Open
            release_shot.set()
        plan.postProcessSequence(
            sti.postTarget("Analysis", "summary"), {"hold": hold},
            collect=source_target if collect else None,
            wait=0.3 if collect and mode == "deadline" else None,
        )
        source = plan.shotConfig.jobSourceID
        sid = scheduler.addSequence(plan, source).seqid
        (index, entry), = plan.sequenceTable.items()
        shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        parsed = scheduler.parse(local, sti.SequenceEntryID(sid, index))
        wait_for(scheduler, parsed.pid)
        wait_for(scheduler, scheduler.play(parsed.pid, source).sid)
        if collect and mode == "initial":
            assert shot_settled.wait(5)
            scheduler.closeSequence(sid)
        wait_for(scheduler, sid)
        return sid

    try:
        first = scan(True)
        assert entered.wait(5)
        second = scan(False)
        while True:
            update = updates.get(timeout=5)
            if update.seqid == second and update.run != "acquiring":
                break
        assert (update.finished, update.total, update.run) == (1, 1, "completed")
        if mode in ("delayed", "deadline"):
            assert (update.collection, update.analysis) == ("waiting", "pending")
            if mode == "delayed":
                release_shot.set()
            update = updates.get(timeout=5)
        expected = {"off": "off", "deadline": "partial"}.get(mode, "ready")
        assert update.seqid == second and update.run == "completed"
        assert (update.collection, update.analysis) == (expected, "pending")
        if mode == "deadline":
            # Deliver the late result before the final worker can start.
            release_shot.set()
            assert shot_settled.wait(5)
        assert calls == [first]
    finally:
        release_shot.set()
        release.set()

    for sid, phase in [(first, "success"), (second, "running"), (second, "success")]:
        update = updates.get(timeout=5)
        assert update.seqid == sid and update.analysis == phase
        if sid == second:
            assert update.collection == expected
        if phase == "success":
            assert update.results == {"points": 1}
    assert calls == [first, second]


def test_preview_owner_order_and_conflicting_server(stipy_modules, tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    sti, _ = stipy_modules
    owner = sti.LocalDevice("Owner", "localhost", 1, "root")
    events = Queue()
    owner.getMessageReceiver().addListener(
        sti.DeviceMessageType.AnalysisPreview, owner.getID(), "preview", events.put)
    owner.addPostProcessingSequenceTarget("summary", lambda *args: {"mean": 7})
    scheduler = owner.getEngineScheduler()
    incarnation, floor = owner.getAnalysisCursor()

    def submit(device):
        plan = sti.makesequence(lambda: None, [])
        plan.postProcessSequence(sti.postTarget(device, "summary"), key="view")
        run = scheduler.addSequence(plan, plan.shotConfig.jobSourceID)
        received = []
        while not received or received[-1].state.analysis not in ("failed", "success"):
            event = events.get(timeout=5)
            assert event.state.seqid == run.seqid and event.key == "view"
            assert event.state.owner == owner.getID()
            assert event.incarnation == incarnation
            received.append(event)
        assert len({m.order for m in received}) == 1
        return received

    first, second = submit("Owner"), submit("Owner")
    assert first[-1].state.requestId == second[-1].state.requestId
    assert floor < first[-1].order < second[-1].order
    assert all(m.targetDevice.getTargetServerID() == "root" and not m.diagnostic
               for m in first + second)
    wrong = sti.RawEventTargetDevice(sti.DeviceID("Owner", "localhost", 1, "other"))
    assert all(m.diagnostic for m in submit(wrong))
    assert all(m.diagnostic for m in submit("Missing"))
