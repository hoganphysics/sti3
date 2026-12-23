"""Collect six simulated image means in three ordered pairs. Run next to sequence.py."""

from queue import Queue
from statistics import mean

import stipy as sti

from sequence import Simulation, wait_for


def image_mean(shot, options):
    # Replace these synthetic pixels with the desired region of the shot image.
    pixels = {"upper": [2, 4], "lower": [6, 8]}
    return {"mean": mean(pixels[options["roi"]])}


def summarize(sequence, options, rows):
    pairs = []
    for row in rows:
        if not row.matches:
            print(row.index, row.reason)
        pairs.append([match.result["mean"] if match.status == "ok" else None
                      for match in row.matches])
    return {"pairs": pairs}


def main():
    device = Simulation("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    device.addPostProcessingTarget("mean", image_mean)
    device.addPostProcessingSequenceTarget("summary", summarize)
    source = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")
    final = sti.postTarget("Analysis", "summary")
    channel = sti.RawEventTarget(device.getID(), 0)
    completed = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "summary", completed.put
    )

    def timing():
        sti.setvar("x", 0.0)
        sti.event(channel, 10_000_000, sti.var("x"))
        for roi in ("upper", "lower"):
            sti.postProcess(source, {"roi": roi}, key=roi)
        sti.postProcessSequence(final, collect=source)

    plan = sti.makesequence(timing, [{"x": x} for x in (-1.0, 0.0, 1.0)])
    plan.postProcessSequence(final, collect=source, wait=None)  # Same request, merged.
    scheduler = device.getEngineScheduler()
    owner = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, owner)
    for index, entry in plan.sequenceTable.items():
        shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
        wait_for(scheduler, parsed.pid)
        wait_for(scheduler, scheduler.play(parsed.pid, owner).sid)

    message = completed.get(timeout=5)
    assert message.seqid == run.seqid
    assert message.status == sti.PostProcessingStatus.Success, message.errorMessage
    assert message.results == {"pairs": [[3, 7]] * 3}, message.results
    print(message.results)


if __name__ == "__main__":
    main()
