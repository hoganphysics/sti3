"""One trusted Python analysis per fresh interpreter. Also the child entry point."""

import atexit
import importlib
import inspect
import json
import marshal
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import weakref
from types import MappingProxyType


# Native workers must finish while they can still acquire the GIL. Track
# each device once, even if it registers several targets or overrides __eq__.
_devices = weakref.WeakValueDictionary()


def register_device(device):
    _devices[id(device)] = device


@atexit.register
def _stop_devices():
    for device in list(_devices.values()):
        device.stopPostProcessing()


def validate(entry, execution, startup, grace):
    module, _, name = entry.partition(":")
    if (module == "__main__" or not name.isidentifier()
            or not all(part.isidentifier() for part in module.split("."))):
        raise ValueError("Expected importable module:function")
    if not execution or not startup or grace > 5000:
        raise ValueError("Positive execution and startup limits required, grace at most 5000 ms")


def _freeze(value):
    if isinstance(value, dict):
        return MappingProxyType({key: _freeze(item) for key, item in value.items()})
    if isinstance(value, (list, tuple)):
        return tuple(map(_freeze, value))
    return value


def _child(folder, startup_deadline):
    # Only the parent writes this file. No device objects or pickled code.
    try:
        with (folder / "input").open("rb") as stream:
            paths, entry, shot, options = marshal.load(stream)
        sys.path[:] = paths
        module, name = entry.split(":")
        callback = getattr(importlib.import_module(module), name)
        if not inspect.isfunction(callback) or callback.__qualname__ != name:
            raise TypeError("Expected a top-level Python function")
        shot, options = _freeze(shot), _freeze(options)
        canceled = (folder / "cancel").exists
        if canceled():
            return
        # Publish atomically. The parent uses this clock even if polling is late.
        marker = folder / "starting"
        start = time.monotonic_ns()
        marker.write_text(str(start))
        marker.replace(folder / "started")
        if start >= startup_deadline or canceled():
            return
        result = callback(shot, options, canceled)
        if not isinstance(result, dict) or not all(isinstance(key, str) for key in result):
            raise TypeError("Analysis must return a dictionary with string keys")
        payload = json.dumps([result, None], allow_nan=False)
    except BaseException as exc:
        payload = json.dumps([None, f"{type(exc).__name__}: {exc}"])
    (folder / "reply").write_text(payload, encoding="utf-8")
    stamp = folder / "finishing"
    stamp.write_text(str(time.monotonic_ns()))
    stamp.replace(folder / "finished")


def _reap(child, folder, grace):
    if child.poll() is not None:
        return
    try:
        (folder / "cancel").touch()
        child.wait(timeout=grace / 1000)
    except (OSError, subprocess.TimeoutExpired):
        child.kill()
        child.wait(timeout=2)


def run(entry, shot, options, execution, startup, grace, canceled, on_timeout=None):
    """Use private files so neither a partial pipe write nor callback output can block supervision."""
    def timeout(reason):
        if on_timeout is not None:
            on_timeout(reason)
        raise RuntimeError(reason)

    with tempfile.TemporaryDirectory(prefix="sti-analysis-") as directory:
        folder = Path(directory)
        with (folder / "input").open("wb") as stream:
            marshal.dump((list(sys.path), entry, shot, options), stream)
        if canceled():
            raise RuntimeError("post-processing canceled")
        limit = time.monotonic_ns() + startup * 1_000_000
        # One launch attempt per invocation. Never replay work after a crash.
        child = subprocess.Popen([sys.executable, "-B", __file__, directory, str(limit)],
                                 stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL)
        try:
            started = folder / "started"
            finished = folder / "finished"
            running = False
            while True:
                exited = child.poll() is not None
                now = time.monotonic_ns()
                if canceled():
                    raise RuntimeError("post-processing canceled")
                done = finished.exists()
                if not running and started.exists():
                    start = int(started.read_text())
                    if start >= limit:
                        timeout("startup_timeout")
                    running = True
                    limit = start + execution * 1_000_000
                if done:
                    now = int(finished.read_text())
                if now >= limit:
                    timeout("execution_timeout" if running else "startup_timeout")
                if done:
                    # The reply is final. Interpreter teardown is bounded
                    # separately, even if an atexit hook never returns.
                    try:
                        child.wait(timeout=0.1)
                    except subprocess.TimeoutExpired:
                        pass
                    break
                if exited:
                    raise RuntimeError(f"analysis child exited without reply ({child.returncode})")
                time.sleep(min(0.005, (limit - now) / 1e9))
            with (folder / "reply").open(encoding="utf-8") as stream:
                result, error = json.load(stream)
            if error:
                raise RuntimeError(error)
            return result
        finally:
            _reap(child, folder, grace)


if __name__ == "__main__":
    _child(Path(sys.argv[1]), int(sys.argv[2]))
