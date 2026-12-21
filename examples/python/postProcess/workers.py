"""Run four image means for one simulated shot without a name service."""

from queue import Queue

import stipy as sti
from sequence import Simulation, wait_for


def run(workers=4):
    device = Simulation("Analysis", "localhost", 0, "root")
    device.setPostProcessingWorkers(workers)
    completed = Queue()

    def image_mean(shot, options):
        pixels = options["pixels"]
        result = {"mean": sum(pixels) / len(pixels)}
        completed.put((options["index"], result))
        return result

    device.addPostProcessingTarget("mean", image_mean)
    device.addOutputChannel(0, sti.MixedValueType.Double, "simulated")
    channel = sti.RawEventTarget(device.getID(), 0)
    target = sti.postTarget(sti.RawEventTargetDevice(device.getID()), "mean")

    def timing():
        sti.event(channel, 10_000_000, 1.0)
        for index in range(4):
            sti.postProcess(target, {"index": index, "pixels": [index, index + 2]})

    shot = sti.makeshot(timing)
    scheduler = device.getEngineScheduler()
    parsed = scheduler.parse(sti.LocalShot(shot.shotconfig(), shot.rootgroup()))
    wait_for(scheduler, parsed.pid)
    wait_for(scheduler, scheduler.play(parsed.pid, shot.shotconfig().jobSourceID).sid)
    return [completed.get(timeout=5) for _ in range(4)]


if __name__ == "__main__":
    print(sorted(run()))
