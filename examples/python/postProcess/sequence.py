"""Three simulated shots, live progress and one final summary. Run with STIPy installed."""

from queue import Queue
from time import monotonic, sleep

import stipy as sti


class Simulation(sti.LocalDevice):
    def writeChannel(self, channel, value):
        return True


def summarize(sequence, options, rows):
    assert sequence.finalized and rows is None
    # The scheduler keeps the inputs available until this callback returns.
    points = 0
    for index in sorted(sequence.sequence.sequenceTable):
        shot = sequence.loadShot(index)
        assert shot.sid == sequence.shots[index]
        points += 1
    return {options["label"]: points}


def wait_for(scheduler, job_id):
    deadline = monotonic() + 5
    while scheduler.getStatus(job_id) != sti.EngineJobStatus.Completed:
        if scheduler.getStatus(job_id) == sti.EngineJobStatus.Canceled or monotonic() >= deadline:
            raise RuntimeError(f"Job did not complete {job_id}")
        sleep(0.01)


def main():
    device = Simulation("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    progress = Queue()
    display = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequenceAnalysisUpdate, device.getID(), "display", display.put
    )

    def on_entry(event, options):
        # Hand off to the display thread. No shot data needs to be loaded here.
        progress.put((options["label"], event))

    device.addPostProcessingSequenceTarget("summary", summarize, onEntry=on_entry).addOption("label")
    target = sti.postTarget("Analysis", "summary")
    options = {"label": "points"}
    completed = Queue()
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequencePostProcessingComplete, device.getID(), "summary", completed.put
    )
    channel = sti.RawEventTarget(device.getID(), 0)

    def timing():
        sti.setvar("x", 0.0)
        sti.event(channel, 10_000_000, sti.var("x"))
        sti.postProcessSequence(target, options)

    plan = sti.makesequence(timing, [{"x": x} for x in (-1.0, 0.0, 1.0)])
    plan.postProcessSequence(target, options)  # Merges with all three timing declarations.
    scheduler = device.getEngineScheduler()
    source = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, source)
    for index, entry in plan.sequenceTable.items():
        shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
        local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
        parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
        wait_for(scheduler, parsed.pid)
        played = scheduler.play(parsed.pid, source)
        wait_for(scheduler, played.sid)

        label, event = progress.get(timeout=5)
        assert event.seqid == run.seqid and event.index == index
        print(label, event.finished, "/", event.total, event.saveStatus)

    message = completed.get(timeout=5)
    assert message.seqid == run.seqid
    assert message.status == sti.PostProcessingStatus.Success, message.errorMessage
    assert message.results == {"points": 3}
    updates = []
    while not updates or updates[-1].analysis not in ("success", "failed"):
        updates.append(display.get(timeout=5))
    assert [m.finished for m in updates if m.run == "acquiring"] == [1, 2, 3]
    assert any(m.run == "completed" and m.analysis == "pending" for m in updates)
    assert all(m.collection == "off" and m.requestId == message.requestId for m in updates)
    assert updates[-1].results == message.results
    assert updates[-1].analysis == "success"
    assert display.empty() and completed.empty() and progress.empty()
    print(message.results)


if __name__ == "__main__":
    main()
