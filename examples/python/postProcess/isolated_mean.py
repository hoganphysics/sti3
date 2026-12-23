"""Importable child callback and single-shot simulation. No STIPy import in the child."""

from queue import Queue
from statistics import mean
import os
import time


def image_mean(shot, options, canceled):
    if options["roi"] == "upper":
        time.sleep(60)  # Simulate a library call that ignores cancellation.
    data = shot["measurements"][0]["data"]
    if options["image"]:
        assert (data["width"], data["height"]) == (2, 2)
        data = data["pixels"]
    assert isinstance(data, bytes)
    # The two bytes in the lower row or on the opposite diagonal.
    pixels = data[2:] if options["roi"] == "lower" else data[1:3]
    return {"mean": float(mean(pixels)), "pid": os.getpid()}


def main(image=True):
    import stipy as sti
    from sequence import wait_for

    class Camera(sti.LocalDevice):
        def readChannel(self, channel, value):
            pixels = sti.BinaryData(bytes([1, 9, 5, 3]))
            return sti.Image(pixels, width=2, height=2) if image else pixels

    device = Camera("Camera", "localhost", 0, "root")
    device.addInputChannel(0, sti.MixedValueType.Image if image else sti.MixedValueType.Binary, "camera")
    device.addIsolatedPostProcessingTarget(
        "mean", "isolated_mean:image_mean", executionTimeoutMs=200, graceMs=50
    )
    source = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")
    final = sti.postTarget("Camera", "summary")
    channel = sti.RawEventTarget(device.getID(), 0)
    completed = Queue()

    def summarize(sequence, options, rows):
        assert rows[0].outcome.execution == sti.SequenceExecution.Completed
        assert rows[0].outcome.save == sti.SequenceSave.Saved
        matches = rows[0].matches
        return {"errors": [m.error for m in matches],
                "means": [m.result["mean"] for m in matches if m.status == "ok"],
                "pids": [m.result["pid"] for m in matches if m.status == "ok"]}

    device.addPostProcessingSequenceTarget("summary", summarize)
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "summary", completed.put
    )

    def timing():
        sti.setvar("x", 0.0)
        sti.meas(channel, 10_000_000)
        for roi in ("upper", "lower", "diagonal"):
            sti.postProcess(source, {"roi": roi, "image": image}, key=roi)

    plan = sti.makesequence(timing, [{"x": 0.0}])
    plan.postProcessSequence(final, collect=source, wait=None)
    scheduler = device.getEngineScheduler()
    owner = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, owner)
    for index, entry in plan.sequenceTable.items():
        shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
        wait_for(scheduler, parsed.pid)
        wait_for(scheduler, scheduler.play(parsed.pid, owner).sid)

    message = completed.get(timeout=10)
    assert message.status == sti.PostProcessingStatus.Success, message.errorMessage
    result = message.results
    print(result)
    assert result["errors"] == ["execution_timeout", "", ""]
    assert result["means"] == [4, 7]
    assert len(set(result["pids"])) == 2
    return device


if __name__ == "__main__":
    main()
