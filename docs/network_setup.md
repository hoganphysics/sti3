# STI3 CORBA Network Configuration Guide
*(omniORB endpoints, NameService, and device callbacks)*

This document explains how to correctly configure CORBA networking for:

- **omniNames (NameService)**
- **STIServer**
- **STI devices** (which support callbacks, so they are also CORBA servers)

It focuses on *multi-host lab environments*, where machines may have multiple NICs and firewalls.

Your configuration format is:

```
[NetworkHub]
NameService = <ip>:<port>

[omniORB]
key = value
```

All `omniORB` settings described below become `-ORB...` arguments internally.

---

## 1️⃣ NameService (omniNames)

Run omniNames on your Ubuntu server and force it to publish a reachable address.

On the **omniNames host** (e.g., `192.168.1.242`):

```
-ORBendPoint giop:tcp::2809
-ORBendPointPublish giop:tcp:192.168.1.242:2809
```

This ensures:

- omniNames listens on port **2809** on all interfaces  
- It **publishes** an address all clients can reach  
  (critical on multi-NIC systems)

---

## 2️⃣ All Clients Must Know Where NameService Lives

Configure every STI3 component to use the same NameService:

```
[NetworkHub]
NameService = 192.168.1.242:2809
```

Your code should translate this into:

```
-ORBInitRef NameService=corbaname::192.168.1.242:2809/NameService
```

---

## 3️⃣ STIServer Endpoint Configuration

STIServer is a **CORBA server**. Give it a fixed endpoint and published address:

```
[omniORB]
traceLevel = 25
endPoint = giop:tcp::2810
endPointPublish = giop:tcp:192.168.1.242:2810
```

Meaning:

- Listen on port **2810**
- Publish **exactly this host + port** in IORs

🔥 This avoids omniORB choosing the wrong NIC / hostname.

✔️ Open firewall if needed (Ubuntu `ufw` or upstream lab firewall):

```
allow TCP 2810
```

---

## 4️⃣ Devices Are Also Servers (Callbacks)

Even though devices “connect to” STIServer,
**STIServer calls back into devices**.

Therefore devices must expose a stable CORBA endpoint.

Example device configuration:

```
[omniORB]
traceLevel = 25
endPoint = giop:tcp::2820
endPointPublish = giop:tcp:192.168.1.247:2820
```

Rules:

- `endPoint` = where the device listens  
- `endPointPublish` = what STIServer connects to  
- **They must match**
- Use the device’s actual lab IP

✔️ Open Windows firewall inbound:

- Allow TCP port `2820`
- Or allow the Python / C++ STI program

---

## 5️⃣ Minimal Working Connectivity Checklist

### On STIServer host

Check that listeners exist:

```
sudo ss -tulpen | grep 28
```

Expect:

```
*:2809 omniNames
*:2810 STIServer
```

### From device machine (PowerShell)

```
Test-NetConnection 192.168.1.242 -Port 2809
Test-NetConnection 192.168.1.242 -Port 2810
```

Should say:

```
TcpTestSucceeded : True
```

### From STIServer to device

```
nc -vz 192.168.1.247 2820
```

Must succeed.

---

## 6️⃣ Recommended Timeout Settings

These make failures fast instead of multi‑minute hangs:

```
[omniORB]
clientConnectTimeOutPeriod = 2000     # ms
clientCallTimeOutPeriod    = 15000    # ms
scanGranularity            = 1        # seconds
```

---

## 7️⃣ Common Failure Modes & Symptoms

| Symptom | Cause |
|--------|--------|
Client hangs forever when calling STIServer | Wrong STIServer published address |
Client resolves NameService locally only | NameService not publishing correct IP |
Device appears connected but calls timeout | Callback path cannot reach device |
Server log shows connection attempt to wrong device port | `endPointPublish` typo |
Works at home but not lab | Multi‑NIC + missing publish address |
Device shows connected but nothing works | Windows firewall blocking device port |

---

## 8️⃣ Debugging Playbook

### Verify TCP Reachability First

- Windows → Ubuntu:
  ```
  Test-NetConnection <server-ip> -Port 2810
  ```

- Ubuntu → Windows:
  ```
  nc -vz <device-ip> 2820
  ```

If TCP fails, omniORB will never work.

### Look at omniORB Trace

Run with:

```
-ORBtraceLevel 25
```

Useful signs:

- `Client attempt to connect to ...`  
  Shows what address omniORB really believes

- `TRANSIENT_CallTimedOut` or `TIMEOUT_CallTimedOutOnClient`  
  Usually means server is stuck trying to call you back

- `LocateRequest to remote: root/bidir<0>`  
  Reminder that callbacks / bidir are in play

---

## 9️⃣ Summary Rules

1️⃣ Always give **NameService**, **STIServer**, and **Devices** explicit `endPoint` + `endPointPublish`.  
2️⃣ All components must use the same NameService IP via `InitRef`.  
3️⃣ Devices must allow inbound firewall connections.  
4️⃣ Prefer IPs over hostnames in lab environments.  
5️⃣ If something feels random: inspect trace logs and confirm the actual published IOR addresses.

---

If desired, this can be turned into an automated validation tool for STI3 deployment checks.

## Hub lifetime and restart recovery

Ordinary hubs default to `HubLifetime::Persistent`. A generated callback
hub can opt out of naming at construction. The lifetime stays fixed even
if the persistence options change. Give each transient hub its own identity.
The configuration-only transient constructor takes its identity from the
first device even when the configuration specifies a shared hub name.

```cpp
using namespace STI::Network;
NetworkDeviceHub equipment(config);
NetworkDeviceHub client(nameServiceAddress, config, HubLifetime::Transient);
```

In Python, use `stipy.stidevicepy.HubLifetime.Transient` as the third
argument to `NetworkDeviceHub(address, config, lifetime)`. Run
`python examples/python/transient_hub.py` for a local example.
STIPy and the updated Jupyter IPythonDevice select this automatically.

The optional CORBA interface `TDeviceHubWithPolicy` inherits `TDeviceHub`.
Its read-only `registrationPolicy` gives the lifetime and a UUID for the
backing hub instance. Reconnecting the same local hub keeps its UUID even
when a new CORBA wrapper is created. Rebuilding the hub with the same HubID
generates a new UUID.
A transient hub skips its own bindings, incoming scan and pruning. An
updated publisher checks the connected reference before creating the
reverse link under a peer, including configured targets and periodic rebind.
A confirmed legacy peer retains persistent behavior. An offline target or
failed policy query authorizes no new link. The five-second maintenance
pass retries discovery and completes the initial reverse binding for a
configured target once its policy allows publication. This also works with
`SelfRebind=false`, which disables periodic renewal of successful bindings.
Hub and naming calls use a 1.5-second per-call
timeout. Several calls can occur in one pass.

For automatic recovery, keep the target hub ID stable and its root
registration enabled. Clients resolve that root again and redistribute
devices when the reference or incarnation changes. If both hubs connect
at once, they still exchange devices. A failed exchange is retried on
a later maintenance pass and may resend an already delivered device.
Clients can continue
using a healthy connection during a naming outage. Obtain fresh device
and manager handles from the surviving client after a restart. Jobs
interrupted by a crash are not automatically replayed.

Upgrade publishers and both client paths to prevent session entries.
An old publisher may still create a reverse link under a transient ID,
and an old client may retain a stale proxy after a server crash.
An ID-only disconnect from a previous instance cannot identify the
current peer. The maintenance pass checks reciprocity before dropping
the peer. In-process disconnects check the underlying local hub instance
on the receiving side and the original connection on the initiating side.
An existing local connection takes precedence over a naming entry. A
reciprocal registration for the same reference and incarnation keeps the
local connection. A delayed registration from a different instance is rejected.
A retiring local hub can drop its link without disconnecting its replacement.
Existing naming records are left in place. Do not reuse
an identity across simultaneous hubs or switch its lifetime in place.
