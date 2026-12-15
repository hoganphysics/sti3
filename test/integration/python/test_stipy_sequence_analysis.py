"""Local end-only sequence processing. No name service or hardware required."""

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
