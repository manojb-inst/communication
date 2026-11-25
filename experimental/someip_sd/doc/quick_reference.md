<!--
*******************************************************************************
Copyright (c) 2026 Contributors to the Eclipse Foundation

See the NOTICE file(s) distributed with this work for additional
information regarding copyright ownership.

This program and the accompanying materials are made available under the
terms of the Apache License Version 2.0 which is available at
https://www.apache.org/licenses/LICENSE-2.0

SPDX-License-Identifier: Apache-2.0
*******************************************************************************
-->

# SOME/IP-SD Daemon - Quick Reference Guide

## File Structure

```
experimental/someip_sd/
├── BUILD                           # Bazel build rules (line 40: someip_sd_daemon target)
├── README.md                        # Design overview with mermaid diagrams
├── daemon/
│   ├── main.cpp                     # Entry point: creates Configuration, ServiceManager, Router, Facade
│   ├── sd_facade.h|cpp              # Bridges clients (message_passing) ↔ ServiceManager
│   ├── sd_only_router.h|cpp         # Implements ServiceRouter interface; manages SD UDP endpoints
│   ├── event_module_client.h|cpp    # Thread-safe wrapper for event module communication
│   └── [socket/timer/endpoint setup code inside SdOnlyRouter]
│
├── protocol/
│   ├── sd_protocol.h                # 16-byte fixed client↔daemon protocol (Encode/Decode)
│   └── event_module_protocol.h      # Routing commands to event module (AddRoute, etc.)
│
├── event_module/
│   ├── main.cpp                     # Event module server
│   ├── event_module.h|cpp           # Receives routing commands; manages LoLa endpoints
│   └── [LoLa GenericSkeleton/GenericProxy code]
│
├── client/
│   ├── sd_client.h|cpp              # Client library for connecting to daemon
│   ├── test_provider.cpp            # Test app: offers service 0x2345/0x0001
│   └── test_client.cpp              # Test app: requests & subscribes
│
└── test/
    ├── someip_sd_scenario.py         # Integration test scenario
    └── config/mw_com_config.json    # Test LoLa deployment config
```

---

## Three Core Modules at a Glance

| Aspect | Configuration (lg-someip) | ServiceManager (lg-someip) | SdOnlyRouter (custom) |
|--------|---------------------------|----------------------------|----------------------|
| **Purpose** | Defines services, events, network | SOME/IP-SD protocol state machine | UDP endpoints + task scheduling |
| **Created in** | main.cpp:46 (via ServiceMgr ctor) | main.cpp:46 | main.cpp:43 |
| **Lives in** | ServiceManager object | daemon process | daemon process |
| **Key APIs** | `Configuration::get_services()` | `on_internal/external_message()` `add_route()`, etc. | Implements `lgsomeip::ServiceRouter` |
| **Thread** | Single (multiplexer) | Single (multiplexer) | Single (multiplexer) |
| **Calls into** | - | ServiceRouter (SdOnlyRouter) | EventModuleClient |
| **Called by** | - | SdFacade (via Post) | ServiceManager (callbacks) |
| **Network** | - | Via ServiceRouter | Direct UDP 30491 (SD) |

---

## Object Lifecycle

```
main()
│
├─ 1. EventModuleClient event_module
│    ├─ Tries connecting for 2 seconds
│    └─ Background retry if fails
│
├─ 2. SdOnlyRouter router(&event_module)
│    ├─ Owns: multiplexer, UDP endpoints, task pipe
│    └─ NOT yet initialized
│
├─ 3. ServiceManager service_manager(argv[1], &router)
│    ├─ Loads configuration from JSON
│    └─ NOT yet started
│
├─ 4. router.SetServiceManager(&service_manager)
│    └─ Router can now post tasks to ServiceManager
│
├─ 5. SdFacade facade(service_manager, router)
│    ├─ Registers message_passing server
│    └─ Owns: per-client state, availability tracking
│
├─ 6. service_manager.init()
│    └─ Builds internal configuration objects
│
├─ 7. service_manager.start()
│    ├─ Starts internal state machine
│    └─ Multiplexer thread begins running
│
└─ 8. facade.Start()
     ├─ Starts message_passing listener
     └─ Clients can now connect

[Signals SIGINT/SIGTERM]
│
└─ Shutdown:
   facade.Stop()
   service_manager.stop()
   [all destructors run in reverse order]
```

---

## Three-Way Data Flow

### Request → Discovery → Reply

```
Client Request (message_passing)
     │
     ▼
SdFacade.HandleClientMessage()
     │
     ├─ Post(task) to multiplexer
     │
     └─→ Task executes on multiplexer thread:
         │
         ├─ Encode as internal SD message
         │
         └─→ ServiceManager.on_internal_message(sd_bytes)
             │
             ├─ [Process by state machine]
             │
             └─→ ServiceRouter callbacks:
                 ├─ add_route(service_id, instance_id, app_id=0, remote_addr, ...)
                 │  └─ Callback runs on multiplexer (synchronous)
                 │     └─ SdOnlyRouter.add_route()
                 │        ├─ Query Configuration for events
                 │        └─ EventModuleClient.Send(AddRoute)
                 │
                 └─ send_internal_message(sd_bytes)
                    └─ Callback via InternalMessageHandler
                       └─ SdFacade.HandleServiceManagerMessage(client_id, sd_bytes)
                          └─ Notify(client_id, kAvailability)
                             └─ Client receives availability notification
```

### Configuration → ServiceManager → EventModule

```
Configuration JSON: {"services": [{"service_id": "0x1234", "instances": [...]}]}
     │
     ▼
ServiceManager.init()
     ├─ Loads Configuration object
     └─ Stores in internal registry
     
When add_route(service_id=0x1234, instance_id=0x5678) called:
     │
     ▼
SdOnlyRouter.add_route()
     ├─ Query ServiceManager.get_configuration()
     ├─ Lookup: config.get_services()[service_id].instances[instance_id].events
     └─ Build EventModuleClient message with event list
         └─ Send(AddRoute{service, instance, events[], remote_ip, remote_port})
```

---

## Threading Guarantee

```
╔════════════════════════════════════════════════════════╗
║ ALL ServiceManager calls happen on ONE thread          ║
║ ALL SdFacade.clients_[] mutations happen on ONE thread ║
║ → NO LOCKS INSIDE THESE MODULES                        ║
╚════════════════════════════════════════════════════════╝

Thread 1 (Client threads)      Thread 2 (Multiplexer thread)
   │                                 │
   │ client.send(msg) ───┐           │
   │                     │           │
   │                     └──► SdFacade.msg_handler()
   │                          │
   │                          ├─ Post(lambda) ──────────┐
   │                          │                          │
   │                          └─ return                 │
   │                                                     │
   │                                        ▼ multiplexer
   │ [client continues                   wakes up
   │  without waiting]                      │
   │                                        ├─ RunPostedTasks()
   │                                        │  └─ lambda()
   │                                        │     ├─ ServiceMgr
   │                                        │     ├─ Facade state
   │                                        │     └─ Callbacks
   │                                        │
   │                                        └─ sleep

Event module thread
   │
   │ event_mod.Send(AddRoute) ──► EventModuleClient.Send()
   │                               ├─ Check if connected
   │                               ├─ message_passing.send()
   │                               └─ return (non-blocking)
   │
   │ [doesn't wait]
```

---

## Message Exchange Protocols

### 1. Client ↔ Daemon (via score::message_passing)

**Direction**: Bidirectional; client uses SendWaitReply for requests, daemon uses Notify for async notifications

**Wire Format** (16 bytes, little-endian):
```
Byte  0: Version (0x01)
Byte  1: Opcode (0x01=Register, 0x02=RequestService, 0x81=Availability, etc.)
Bytes 2-3: Service ID (little-endian u16)
Bytes 4-5: Instance ID (little-endian u16)
Byte  6: Major version
Byte  7: Flag (0=false, 1=true)
Bytes 8-11: Minor version (little-endian u32)
Bytes 12-13: Eventgroup ID (little-endian u16)
Bytes 14-15: Client ID (little-endian u16)
```

**Request/Reply**:
- `Register` (0x01) → reply with assigned `client_id`
- `RequestService` (0x02) → no reply; availability notified later
- `Subscribe` (0x04) → no reply; subscription state notified later
- `OfferService` (0x06) → reply with ACK or error
- `StopOfferService` (0x07) → reply with ACK

**Notifications**:
- `Availability` (0x81) - flag: 0=unavailable, 1=available
- `SubscriptionState` (0x82) - flag: 0=lost, 1=acknowledged

### 2. Daemon ↔ Event Module (via score::message_passing)

**Direction**: Daemon → Event Module only (commands)

**Commands**:
1. `AddRoute` - remote service appeared (remote_ip, remote_port, events[], local_port)
2. `RemoveRoute` - remote service disappeared
3. `AddSubscription` - local client subscribed to event
4. `RemoveSubscription` - local client unsubscribed
5. `AddProvidedService` - local service being offered (events[], port, major version)
6. `AddRemoteSubscriber` - remote subscriber to local service (remote_ip, remote_port)
7. `RemoveRemoteSubscriber` - remote subscriber left

---

## Key Method Reference

### SdFacade Entry Points

| Method | Caller | Thread | Purpose |
|--------|--------|--------|---------|
| `HandleClientMessage(client_id, msg)` | message_passing | Any | Route client request → Post to multiplexer |
| `HandleServiceManagerMessage(client_id, bytes)` | SdOnlyRouter (callback) | Multiplexer | Route ServiceManager reply to client → Notify |
| `HandleClientDisconnect(client_id)` | message_passing | Any | Cleanup client state → Post to multiplexer |
| `Notify(client_id, msg)` | HandleServiceManagerMessage | Multiplexer | Send async notification to client |

### SdOnlyRouter Entry Points

| Method | Caller | Thread | Purpose |
|--------|--------|--------|---------|
| `Post(task)` | SdFacade, timers | Any | Queue work for multiplexer |
| `on_message(endpoint, bytes, len)` | UDP endpoints | Multiplexer | Receive SD packet |
| `SetInternalMessageHandler(cb)` | SdFacade | Main | Register callback for internal messages |
| `add_route(..., app_id=0)` | ServiceManager | Multiplexer | Forward to event module |
| `send_internal_message(bytes, client_id)` | ServiceManager | Multiplexer | Call InternalMessageHandler |
| `send_external_sd_message(bytes, addr, multicast)` | ServiceManager | Multiplexer | Send SD packet |

### ServiceManager Entry Points (called BY SdOnlyRouter/SdFacade)

| Method | Caller | Thread | Purpose |
|--------|--------|--------|---------|
| Constructor | main | Main | Load configuration JSON |
| `init()` | main | Main | Initialize configuration objects |
| `start()` | main | Main | Start state machine |
| `stop()` | main | Main | Stop state machine |
| `on_internal_message(bytes)` | SdFacade (via Post) | Multiplexer | Process client request |
| `on_external_message(endpoint, bytes, reboot)` | SdOnlyRouter.on_message | Multiplexer | Process SD packet |
| `on_disconnected_application(app_id)` | SdFacade (via Post) | Multiplexer | Cleanup after client disconnect |

---

## Troubleshooting Guide

### "event module not reachable yet, routing commands are dropped"
- **Cause**: Event module server not running when daemon started
- **Fix**: Start daemon after event module, or ignore (it retries in background)

### SD packets not leaving daemon
- **Check**: UDP port 30491 open and interface up
- **Check**: Configuration file specifies correct network device
- **Check**: Multicast group 224.244.224.245 reachable

### Client doesn't get availability notification
1. Did client call RequestService first? (Post FindService to ServiceManager)
2. Is daemon connected to event module? (Check "routing commands dropped" message)
3. Did remote service actually send OfferService? (Check network traces)

### Configuration not being read
- **Check**: File path valid and readable
- **Check**: JSON is valid lg-someip format (see test/config/mw_com_config.json)
- **Error**: ServiceManager constructor throws → check daemon logs

### Events from event module showing up incorrectly
- **Check**: EventModuleClient connected (see "event module not reachable" message)
- **Check**: AddRoute/AddSubscription messages are being sent (use network traces)
- **Check**: LoLa deployment config matches offered services

---

## Common Code Patterns

### Post a task to multiplexer

```cpp
router.Post([this, service_id, instance_id]() {
    service_manager.on_internal_message(sd_bytes);
});
```

### Forward routing command to event module

```cpp
event_module_protocol::Message msg{};
msg.opcode = event_module_protocol::Opcode::AddRoute;
msg.service = service_id;
msg.instance = instance_id;
// ... fill in event details ...
ForwardToEventModule(msg);  // thread-safe
```

### Notify client async

```cpp
Notify(client_id, protocol::Message{
    .opcode = protocol::Opcode::kAvailability,
    .service = service_id,
    .instance = instance_id,
    .flag = 1,  // available
    .client_id = client_id
});
```

---

## Testing Commands

```bash
# Build daemon
bazel build //experimental/someip_sd:someip_sd_daemon

# Start daemon with test config (needs terminal 1)
bazel-bin/experimental/someip_sd/someip_sd_daemon \
  experimental/someip_sd/test/config/someip_sd_scenario.json

# In terminal 2: start event module
bazel build //experimental/someip_sd:someip_event_module
bazel-bin/experimental/someip_sd/someip_event_module

# In terminal 3: run test provider
bazel build //experimental/someip_sd:someip_sd_test_provider
bazel-bin/experimental/someip_sd/someip_sd_test_provider

# In terminal 4: run test client
bazel build //experimental/someip_sd:someip_sd_test_client
bazel-bin/experimental/someip_sd/someip_sd_test_client

# Or run full integration test
bazel test //experimental/someip_sd/test:someip_sd_docker_test
```

---

## See Also

- [someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md) - Detailed module breakdown
- [integration_sequence_diagrams.md](./integration_sequence_diagrams.md) - Sequence diagrams
- [experimental/someip_sd/README.md](../README.md) - Design overview
- [experimental/someip_sd/protocol/sd_protocol.h](../protocol/sd_protocol.h) - Protocol spec
- https://github.com/leaningtech/lg-someip - upstream reference
