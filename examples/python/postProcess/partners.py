"""Simulate separate owner and analysis devices on one local hub."""

from queue import Queue

import stipy as sti

from collection import image_mean, summarize
from sequence import Simulation, wait_for


def main():
    owner = Simulation("Owner", "localhost", 1, "root")
    analysis = Simulation("Analysis", "localhost", 2, owner.getID().getID())
    owner.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    owner.addPartner(analysis.getID())
    analysis.addPartner(owner.getID())
    analysis.addPostProcessingTarget("mean", image_mean)
    analysis.addPostProcessingSequenceTarget("summary", summarize)
    hub = sti.LocalDeviceHub(sti.HubID("simulation", "localhost", 0))
    assert hub.addDevice(owner)
    assert hub.addDevice(analysis)

    completed = Queue()
    analysis.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, analysis.getID(), "summary", completed.put
    )
    target = sti.RawEventTargetDevice(analysis.getID())
    mean = sti.postTarget(target, "mean")
    summary = sti.postTarget(target, "summary")
    channel = sti.RawEventTarget(owner.getID(), 0)

    def timing():
        sti.setvar("x", 0.0)
        sti.event(channel, 10_000_000, sti.var("x"))
        for roi in ("upper", "lower"):
            sti.postProcess(mean, {"roi": roi}, key=roi)

    plan = sti.makesequence(timing, [{"x": x} for x in (-1.0, 0.0, 1.0)])
    plan.postProcessSequence(summary, collect=mean, wait=None)
    scheduler = owner.getEngineScheduler()
    source = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, source)
    for index, entry in plan.sequenceTable.items():
        shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
        wait_for(scheduler, parsed.pid)
        wait_for(scheduler, scheduler.play(parsed.pid, source).sid)

    message = completed.get(timeout=5)
    assert message.seqid == run.seqid
    assert message.status == sti.PostProcessingStatus.Success, message.errorMessage
    assert message.results == {"pairs": [[3, 7]] * 3}, message.results
    print(message.results)
    hub.disconnect()


if __name__ == "__main__":
    main()
