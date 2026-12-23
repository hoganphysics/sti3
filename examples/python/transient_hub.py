"""Run a local callback hub without publishing a naming-service entry."""

from uuid import uuid4

import stipy
import stipy.stidevicepy as devices


def main():
    config = stipy.Configuration()
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:")
    config.set("omniORB", "endPointPublish", "giop:tcp:127.0.0.1:")
    # No target or naming service is needed for this local-only example.
    hub = devices.NetworkDeviceHub(
        "127.0.0.1:9", config, devices.HubLifetime.Transient
    )
    device = devices.LocalDevice(f"Callback-{uuid4()}", "localhost", 0, "root")
    try:
        if not hub.addDevice(device):
            raise RuntimeError("Cannot attach callback device")
        hub.run(False)
        print(hub.getID().getID())
    finally:
        hub.shutdown()


if __name__ == "__main__":
    main()
