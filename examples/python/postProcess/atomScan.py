"""Simulate two ROI fits per entry with the last result held until 3/3."""

from pathlib import Path
from queue import Queue
from threading import Event

import stipy as sti

from sequence import Simulation, wait_for


def fit_atoms(shot, options):
    # A fixed profile with unit integral. Least squares fits its amplitude N.
    profile = (0.25, 0.5, 0.25)
    scale = {"upper": 100, "lower": 60}[options["roi"]]
    pixels = [scale * (2 - options["x"] ** 2) * p for p in profile]
    count = sum(p * y for p, y in zip(profile, pixels)) / sum(p * p for p in profile)
    return {"N": count}


def curve(sequence, options, rows):
    table = sequence.sequence.sequenceTable
    points = []
    for row in rows:
        # A repeated scan may have several rows with the same numeric index.
        entry = table[row.index]
        x = next(v.value().getValue() for v in entry.overwritten if v.name == "x")
        counts = {m.key: m.result["N"] for m in row.matches if m.status == "ok"}
        if len(counts) != 2:
            raise ValueError(f"Incomplete ROI pair at {row.index}")
        points.append([x, counts["upper"], counts["lower"]])
    return {"points": points}


def main():
    device = Simulation("Analysis", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    release = Event()
    fits, finals = [], []
    progress, display = Queue(), Queue()

    def delayed(shot, options):
        fits.append((shot.sequenceEntry.seqIndex, options["roi"]))
        if options["x"] == 1 and options["roi"] == "lower":
            if not release.wait(15):
                raise TimeoutError("Simulated fit was never released")
        return fit_atoms(shot, options)

    def summarize(sequence, options, rows):
        finals.append(sequence.seqid)
        return curve(sequence, options, rows)

    device.addPostProcessingTarget("atoms", delayed)
    device.addPostProcessingSequenceTarget(
        "curve", summarize, onEntry=lambda event, options: progress.put(event)
    )
    device.getMessageReceiver().addListener(
        sti.DeviceMessageType.SequenceAnalysisUpdate, device.getID(), "display", display.put
    )
    timing = str(Path(__file__).with_name("atomTiming.py"))
    plan = sti.makesequence(timing, [{"x": x} for x in (-1.0, 0.0, 1.0)])
    # Direct Python alternative. Here it merges with the timing file declaration.
    target_device = sti.RawEventTargetDevice(device.getID())
    atoms = sti.postTarget(target_device, "atoms")
    plan.postProcessSequence(sti.postTarget(target_device, "curve"), collect=atoms)
    scheduler = device.getEngineScheduler()
    owner = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, owner)
    try:
        for index, entry in plan.sequenceTable.items():
            shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
            local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
            parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
            wait_for(scheduler, parsed.pid)
            wait_for(scheduler, scheduler.play(parsed.pid, owner).sid)
        events = [progress.get(timeout=5) for _ in range(3)]
        assert [e.finished for e in events] == [1, 2, 3]
        for event in events:
            print("Acquisition", event.finished, "/", event.total)
        updates = []
        while not updates or updates[-1].collection != "waiting":
            updates.append(display.get(timeout=5))
        assert [m.finished for m in updates if m.run == "acquiring"] == [1, 2, 3]
        assert updates[-1].run == "completed" and updates[-1].analysis == "pending"
        assert updates[-1].finished == updates[-1].total == 3 and not finals
        print("Run", updates[-1].run, "· Shot results waiting · Analysis pending")
    finally:
        release.set()

    while updates[-1].analysis not in ("success", "failed"):
        updates.append(display.get(timeout=5))
    final = updates[-1]
    assert all(m.owner == device.getID() and m.seqid == run.seqid
               and m.requestId == final.requestId for m in updates)
    assert all(e.requestId == final.requestId for e in events)
    assert final.analysis == "success", final.errorMessage
    assert final.collection == "ready"
    assert len(set(fits)) == len(fits) == 6 and finals == [run.seqid]
    assert progress.empty() and display.empty()
    assert final.results == {"points": [[-1, 100, 60], [0, 200, 120], [1, 100, 60]]}
    print(final.results)


if __name__ == "__main__":
    main()
