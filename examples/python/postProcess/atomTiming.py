"""STI timing file for Sequence Builder. Scan x from -1 to 1 in three steps."""

import stipy as sti

analysis = sti.DeviceID("Analysis", "localhost", 0, "root")
target_device = sti.RawEventTargetDevice(analysis)
atoms = sti.postTarget(target_device, "atoms")
curve = sti.postTarget(target_device, "curve")

sti.setvar("x", 0.0)
x = sti.var("x")
sti.event(sti.RawEventTarget(analysis, 0), 10_000_000, x)
for roi in ("upper", "lower"):
    sti.postProcess(atoms, {"roi": roi, "x": x}, key=roi)
sti.postProcessSequence(curve, collect=atoms, wait=None)
