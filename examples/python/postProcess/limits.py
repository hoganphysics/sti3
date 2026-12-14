"""Configure and inspect a simulated analysis device without a name service."""
from stipy.stidevicepy import LocalDevice


class Analysis(LocalDevice):
    def __init__(self):
        super().__init__("Analysis", "localhost", 0, "root")
        self.configurePostProcessing(capacity=8, fetchTimeoutMs=5000, fitTimeoutMs=60000)
        self.addPostProcessingTarget("imageMean", self.image_mean)

    def image_mean(self, shot, options):
        pixels = options["pixels"]
        if not pixels:
            raise ValueError("image must contain at least one pixel")
        total = 0
        for value in pixels:
            if self.postProcessingState().cancellationRequested:
                raise RuntimeError("analysis interrupted")
            total += value
        return {"mean": total / len(pixels)}


if __name__ == "__main__":
    device = Analysis()
    state = device.postProcessingState()
    print(state.phase, state.queueDepth, state.capacity, state.elapsedMs, state.stalled)
    print(device.image_mean(None, {"pixels": [1, 2, 3]}))
