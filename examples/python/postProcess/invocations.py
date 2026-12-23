"""Inspect two analysis declarations locally, without a device or name service."""
import stipy


def shotmaker():
    fit = stipy.postTarget("AnalysisDevice", "atom number")
    stipy.postProcess(fit, {"roi": [0, 0, 50, 50]}, key="upper")
    stipy.postProcess(fit, {"roi": [0, 50, 50, 50]}, key="lower")


if __name__ == "__main__":
    shot = stipy.makeshot(shotmaker)
    for request in shot.rootgroup().postProcessRequests():
        print(request.key, request.options())
