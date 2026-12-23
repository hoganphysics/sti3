"""Read seven simulated shots on demand using the local sequence owner."""

from time import monotonic, sleep

import stipy as sti


class Simulation(sti.LocalDevice):
    def writeChannel(self, channel, value):
        return True


def wait_for(scheduler, job):
    deadline = monotonic() + 10
    while scheduler.getStatus(job) != sti.EngineJobStatus.Completed:
        if scheduler.getStatus(job) == sti.EngineJobStatus.Canceled or monotonic() >= deadline:
            raise RuntimeError(f"Job did not complete {job}")
        sleep(0.01)


def main():
    device = Simulation("ScanReader", "localhost", 0, "root")
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    channel = sti.RawEventTarget(device.getID(), 0)

    def timing():
        sti.setvar("x", 0.0)
        sti.event(channel, 10_000_000, sti.var("x"))

    plan = sti.makesequence(timing, [{"x": float(i)} for i in range(7)])
    scheduler = device.getEngineScheduler()
    persistence = device.getPersistenceManager()
    source = plan.shotConfig.jobSourceID
    run = scheduler.addSequence(plan, source)
    live = persistence.getSequenceResult(run.seqid)
    with live.retainInputs():
        for index, entry in plan.sequenceTable.items():
            shot = sti.makeshot(timing, entry.overwritten, sti.ShotType.SequenceEntry)
            local = sti.LocalShot(shot.shotconfig(), shot.rootgroup())
            parsed = scheduler.parse(local, sti.SequenceEntryID(run.seqid, index))
            wait_for(scheduler, parsed.pid)
            played = scheduler.play(parsed.pid, source)
            wait_for(scheduler, played.sid)

        wait_for(scheduler, run.seqid)
        result = persistence.getSequenceResult(run.seqid)
        if result.inputError:
            raise RuntimeError(result.inputError)
        for index in sorted(result.sequence.sequenceTable):
            try:
                shot = result.loadShot(index)
            except sti.ShotUnavailableError as exc:
                print(exc)
                continue
            print(index, shot.sid)
        return result


if __name__ == "__main__":
    main()
