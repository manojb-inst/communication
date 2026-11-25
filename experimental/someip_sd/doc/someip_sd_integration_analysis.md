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

# SOME/IP-SD Daemon Integration Analysis
## ServiceManager, Configuration, and SD Endpoint Integration

**Date**: 2026-11-18  
**Repository**: score-communication (experimental/someip_sd:someip_sd_daemon)  
**Reference**: lg-someip stack at https://github.com/leaningtech/lg-someip

---

## Executive Summary

The `someip_sd_daemon` (target: `//experimental/someip_sd:someip_sd_daemon`) integrates three key components:

1. **Configuration Module** (lg-someip): Loads service definitions and configuration from JSON
2. **ServiceManager Module** (lg-someip): State machine handling SOME/IP Service Discovery protocol
3. **SD Endpoint Module** (SdOnlyRouter): Manages SD UDP multicast/unicast communication

These three modules are orchestrated through a **façade pattern** (`SdFacade`) that bridges between:
- Local clients (via `score::message_passing` protocol)
- The lg-someip `ServiceManager` (SD state machine)
- The event module (for data routing)

---

## Architecture Overview

```
┌─────────────────────────────────────────────────────────────────┐
│                      someip_sd_daemon                           │
│                       (main.cpp)                                │
└──────────────────┬──────────────────┬──────────────────┬────────┘
                   │                  │                  │
         ┌─────────▼──────────┐  ┌────▼──────────┐  ┌───▼─────────┐
         │  Configuration     │  │ ServiceManager│  │ SdOnlyRouter│
         │  Module            │  │   Module      │  │  (SD)       │
         │  (lg-someip)       │  │  (lg-someip)  │  │  (Endpoint) │
         │                    │  │               │  │             │
         │ • JSON config      │  │ • SD state    │  │ • UDP mux   │
         │ • Service defs     │  │   machine     │  │ • Timers    │
         │ • Event groups     │  │ • Routing     │  │ • Endpoints │
         │ • Device network   │  │   callbacks   │  │             │
         └────────┬───────────┘  └─────┬─────────┘  └──────┬──────┘
                  │                    │                   │
                  └────────┬───────────┴───────┬──────────┘
                           │                   │
                    ┌──────▼─────────────────┐ │
                    │   SdFacade (Bridge)   │◄┘
                    │                       │
                    │ • Message handler     │
                    │ • Client routing      │
                    │ • State tracking      │
                    └──────┬───┬────────────┘
                           │   │
              ┌────────────┘   └────────────┐
              │                             │
         ┌────▼──────────────────┐  ┌──────▼─────────────┐
         │ Local Clients          │  │ Event Module       │
         │ (via score::           │  │ (Routing commands) │
         │  message_passing)      │  │                    │
         │                        │  │ • AddRoute         │
         │ • Clients              │  │ • AddSubscription  │
         │ • Providers            │  │ • AddProvidedSvc   │
         │ • Subscribers          │  │ • AddRemoteSubcr   │
         │                        │  │ • Remove*          │
         └────────────────────────┘  └────────────────────┘
```

---

## Module-by-Module Integration

### 1. Configuration Module (lg-someip)

**Location**: `@lg_someip//config` (from Bazel dependency)

**Responsibilities**:
- Parses lg-someip JSON configuration file (passed as command-line argument)
- Defines SOME/IP service instances, event groups, and event IDs
- Specifies multicast address, UDP ports (SD 30491, data ports)
- Device network configuration

**Used by**:
- `ServiceManager` constructor uses configuration to initialize service registry
- `SdOnlyRouter` queries configuration to extract event details when forwarding routes

**Key Classes**:
- `lgsomeip::Configuration` - Main config container
- `lgsomeip::ServiceInfo` - Service instance definitions
- Loaded at: `main.cpp:46` - `lgsomeip::ServiceManager constructor`

### 2. ServiceManager Module (lg-someip)

**Location**: `@lg_someip//runtime/ServiceManager.h|cpp`

**Responsibilities**:
- Implements SOME/IP-SD state machine (RFC 6420)
- Maintains service availability state
- Processes internal SD messages from local clients
- Processes external SD messages from the network
- Calls routing callbacks when service state changes

**Integration Points**:
1. **Initialization**:
   ```cpp
   lgsomeip::ServiceManager service_manager{"someip_sd_daemon", argv[1], router};
   router->SetServiceManager(&service_manager);
   service_manager.init();
   service_manager.start();
   ```

2. **Receives messages from two sources**:
   - **Internal** (local clients via `SdFacade`):
     - `on_internal_message(MessageSD)` - client requests
     - `on_disconnected_application(client_id)` - cleanup
   
   - **External** (network via `SdOnlyRouter`):
     - `on_external_message(endpoint, MessageSD, reboot)` - SD packets from peers

3. **Calls routing callbacks** when service state changes:
   - `add_route()` - remote service became available
   - `remove_route()` - remote service became unavailable
   - `add_subscribe_route()` - client subscribed to events
   - `remove_subscribe_route()` - client unsubscribed
   - `send_internal_message()` - reply to local client
   - `send_external_sd_message()` - send SD message to network

### 3. SD Endpoint Module (SdOnlyRouter)

**Location**: `experimental/someip_sd/daemon/sd_only_router.h|cpp`

**Type**: Custom implementation (not lg-someip's PacketRouterHost)

**Responsibilities**:
- Implements `lgsomeip::ServiceRouter` interface
- Creates and manages UDP multicast/unicast SD endpoints
- Runs multiplexer thread (all ServiceManager calls serialized here)
- Manages timer callbacks (QNX-specific)
- Forwards routing decisions to event module

**Key Attributes**:
```cpp
std::shared_ptr<lgsomeip::osabstraction::Multiplexer> multiplexer_;
std::shared_ptr<lgsomeip::Endpoint> multicast_endpoint_;    // SD 224.244.224.245:30491
std::shared_ptr<lgsomeip::Endpoint> unicast_endpoint_;      // SD response endpoint
EventModuleClient* event_module_;                           // Routing commands
```

**Implements ServiceRouter Interface** (`lgsomeip::ServiceRouter`):

| Method Group | Methods | Purpose |
|---|---|---|
| **Lifecycle** | `init()`, `start()`, `stop()` | Setup SD UDP sockets and multiplexer thread |
| **Infrastructure** | `get_multiplexer()`, `get_service_discovery_*_endpoint()`, `make_address()` | Provide lg-someip with router components |
| **Timers** | `message_passing_set_timer()`, `message_passing_kill_timer()` | QNX-specific timer management |
| **SD Messages** | `send_external_sd_message()` | Send SOME/IP-SD packets (unicast or multicast) |
| **Internal Messages** | `send_internal_message()` | Forward local client replies via callback |
| **Data Routing** | `add_route()`, `remove_route()`, `find_connection()` | Forward to event module |
| **Event Subscriptions** | `add_subscribe_route()`, `remove_subscribe_route()` | Forward subscription changes to event module |

---

## Component Integration Flow

### Initialization Sequence (main.cpp)

```
1. main() creates three objects in order:
   
   a) EventModuleClient event_module
      └─ Connects to event module (background retries if not ready)
      
   b) SdOnlyRouter router
      └─ Injected with event_module pointer
      
   c) ServiceManager service_manager
      └─ Loaded with configuration from argv[1]
      └─ Injected with router
      
   d) router->SetServiceManager(&service_manager)
      └─ Router can now post tasks to ServiceManager's multiplexer
      
   e) SdFacade facade
      └─ Bridges clients ↔ ServiceManager ↔ Router
      └─ Registers message_passing server
      
2. Lifecycle:
   service_manager.init()           ───┐
   service_manager.start()          ───┼─── Runs on multiplexer thread
   facade.Start()                   ───┘
   
3. Shutdown on signal:
   facade.Stop()
   service_manager.stop()
```

### Request Flow: Client Service Discovery

```
Client Request
│
└──▶ SdFacade::HandleClientMessage()
     │ (runs on multiplexer thread via Post())
     ├─▶ Translate to internal SD message
     │
     └──▶ ServiceManager::on_internal_message()
          │ (SD state machine processes)
          ├─▶ Sends FindService response
          │
          └──▶ SdFacade::HandleServiceManagerMessage()
              │ (Callback from ServiceManager)
              ├─▶ Encodes reply message
              │
              └──▶ SdFacade::Notify()
                   └─▶ Client receives notification
```

### Request Flow: Remote Service Available

```
Network SD Packet
│
└──▶ SdOnlyRouter::on_message()
     │ (receives on UDP endpoint)
     ├─▶ ServiceManager::on_external_message()
     │   │ (SD state machine processes)
     │   └─▶ ServiceManager::add_route()
     │       │
     │       └──▶ SdOnlyRouter::add_route()
     │           │ (Routing callback)
     │           ├─▶ Extract event details from Configuration
     │           │
     │           └──▶ EventModuleClient::Send(AddRoute)
     │               └─▶ event_module receives routing command
     │
     └──▶ ServiceManager::send_internal_message()
         │ (Notify local subscribers)
         ├─▶ SdFacade::HandleServiceManagerMessage()
         │   │ (Callback from multiplexer)
         │   └─▶ SdFacade::Notify(client, Availability)
         │
         └──▶ Client receives availability notification
```

### Request Flow: Local Client Subscribe

```
Client Subscribe Request
│
└──▶ SdFacade::HandleClientMessage(Subscribe)
     │ (runs on multiplexer thread via Post())
     ├─▶ Encode as internal Subscribe SD message
     │
     └──▶ ServiceManager::on_internal_message()
          │ (SD state machine processes)
          ├─▶ Sends SubscribeAck
          │
          ├─▶ ServiceManager::add_subscribe_route()
          │   │
          │   └──▶ SdOnlyRouter::add_subscribe_route()
          │       │ (Routing callback)
          │       └──▶ EventModuleClient::Send(AddSubscription)
          │
          └──▶ ServiceManager::send_internal_message()
              │ (Notify subscriber)
              └──▶ SdFacade::HandleServiceManagerMessage()
                   └──▶ SdFacade::Notify(client, SubscriptionState)
```

---

## Threading Model

### Multiplexer Thread

The multiplexer thread (created by `SdOnlyRouter`) is the **single point of serialization**:

```
┌─────────────────────────────────────────┐
│   Multiplexer Thread                    │
│   (epoll/select on SD UDP endpoints)    │
├─────────────────────────────────────────┤
│                                         │
│  Tasks posted via Post():               │
│  ├─ SdFacade client message handlers    │
│  └─ Posted tasks execute here           │
│                                         │
│  Receive loop:                          │
│  ├─ SD UDP packets ──▶ ServiceManager   │
│  ├─ Task pipe events ──▶ Post() queue   │
│  └─ Timers (QNX only)                   │
│                                         │
│  Callbacks FROM ServiceManager:         │
│  ├─ send_external_sd_message()          │
│  ├─ send_internal_message()             │
│  ├─ add_route() ──▶ EventModuleClient   │
│  ├─ add_subscribe_route() ──▶ ...       │
│  └─ Other routing calls                 │
│                                         │
└─────────────────────────────────────────┘
```

**Thread Safety**:
- All `ServiceManager` calls happen on this thread
- `SdFacade` message handlers are `Post()`'d to this thread
- `send_internal_message()` is called synchronously from `ServiceManager`, then `SdFacade` re-posts it
- Event module client can send from any thread (thread-safe wrapper)

---

## Message Protocols

### Protocol 1: SD-Client Protocol (via score::message_passing)

**File**: `protocol/sd_protocol.h`

**Direction**: Bidirectional (client ↔ daemon)

**Message Format**: 16-byte fixed layout

```cpp
Opcode | Service | Instance | Major | Flag | Minor | Eventgroup | ClientID
1 byte | 2 bytes | 2 bytes  | 1 byte| 1b   | 4 bytes| 2 bytes  | 2 bytes
```

**Client → Daemon Opcodes**:
- `kRegister` (0x01) - Request client ID
- `kRequestService` (0x02) - Discover service
- `kReleaseService` (0x03) - Stop discovering
- `kSubscribe` (0x04) - Subscribe to events
- `kUnsubscribe` (0x05) - Unsubscribe
- `kOfferService` (0x06) - Offer a service
- `kStopOfferService` (0x07) - Stop offering

**Daemon → Client Opcodes** (Notify):
- `kAvailability` (0x81) - Service available/unavailable
- `kSubscriptionState` (0x82) - Subscription ACK/NACK

### Protocol 2: Daemon-EventModule Protocol

**File**: `protocol/event_module_protocol.h`

**Direction**: Daemon → Event Module (commands only)

**Message Types**:
1. `AddRoute` - Remote service appeared
2. `RemoveRoute` - Remote service disappeared
3. `AddSubscription` - Local client subscribed
4. `RemoveSubscription` - Local client unsubscribed
5. `AddProvidedService` - Local service offer
6. `AddRemoteSubscriber` - Remote subscriber to local service
7. `RemoveRemoteSubscriber` - Remote subscriber left

---

## Configuration Usage

### How Configuration flows through the daemon

```
Configuration JSON File
│
└─▶ main() passes argv[1] path to ServiceManager
   │
   └─▶ ServiceManager constructor loads Configuration
      │
      ├─▶ Stored internally in ServiceManager
      │
      └─▶ Queried by SdOnlyRouter when:
          ├─ add_route() called
          │  └─ Extracts event list for the service
          │     └─ Included in AddRoute message to event module
          │
          └─ add_subscribe_route() called
             └─ Extracts event details for subscription
```

### Configuration Example

A typical lg-someip JSON config contains:

```json
{
  "services": [
    {
      "service_id": "0x2345",
      "instances": [
        {
          "instance_id": "0x0001",
          "events": [
            {"event_id": "0x8001", "type": "field"}
          ]
        }
      ]
    }
  ],
  "device": {
    "network_device": "eth0",
    "ipv4_address": "10.0.3.1",
    "multicast_address": "224.244.224.245",
    "sd_port": 30491
  }
}
```

---

## Error Handling & Edge Cases

### Configuration Issues
- **Missing file**: ServiceManager throws exception → main() catches and exits
- **Invalid JSON**: ServiceManager throws → main() catches
- **Missing events**: SdOnlyRouter logs warning, skips forwarding to event module

### Module Connectivity
- **Event module unavailable**: 
  - Main waits 2 seconds for connection, logs if timeout
  - Routing commands silently dropped if not connected
  - No resync: event module restart requires SD daemon restart

- **Network down**:
  - SD UDP endpoints go down → multiplexer wakes up anyway
  - Stale state remains until network recovers

### Client Disconnection
- `SdFacade::HandleClientDisconnect()` calls
- `ServiceManager::on_disconnected_application(client_id)`
- Cleans up subscriptions and offered services

---

## Key Design Patterns

### 1. Façade Pattern (SdFacade)
Bridges two incompatible interfaces:
- **Client side**: Fixed-size 16-byte `score::message_passing` messages
- **ServiceManager side**: Complex C++ object model

### 2. Service Router Injection Pattern
`ServiceManager` receives `ServiceRouter` interface via constructor:
- Allows testing with mock routers
- Decouples state machine from transport

### 3. Callback + Post Pattern
- `ServiceManager` calls router callbacks synchronously
- Router immediately `Post()`s work back to multiplexer thread
- Avoids deadlocks and reentrancy issues

### 4. Task Queue + Task Pipe Pattern
```cpp
Post(task) {
    tasks_.push_back(task);
    write(task_pipe_write_fd, 1);  // Wakes multiplexer
}

RunPostedTasks() {
    for (auto& task : tasks_) task();
}
```

---

## Dependency Graph

```
score-communication (this repo)
│
├─ someip_sd_daemon
│  │
│  ├─ dep: @lg_someip//:daemon_core
│  │  ├─ ServiceManager (runtime/)
│  │  ├─ Configuration (config/)
│  │  ├─ Endpoints (endpoint/)
│  │  ├─ Multiplexer (multiplex/)
│  │  └─ ServiceRouter interface (packetrouter/)
│  │
│  ├─ dep: //score/message_passing
│  │  └─ IServer, IServerConnection (client protocol)
│  │
│  └─ dep: :sd_protocol
│     └─ Fixed 16-byte message format
│
├─ someip_event_module
│  │
│  ├─ dep: :sd_protocol
│  ├─ dep: //score/message_passing
│  └─ Receives routing commands, manages LoLa endpoints
│
└─ test clients (someip_sd_test_client, someip_sd_test_provider)
   └─ dep: :sd_client library
```

---

## Summary Table

| Component | Type | Responsibility | Integration | 
|-----------|------|-----------------|-------------|
| **Configuration** | lg-someip | Service definitions, network setup | Loaded by ServiceManager, queried by SdOnlyRouter |
| **ServiceManager** | lg-someip | SOME/IP-SD protocol state machine | Core logic; calls ServiceRouter callbacks |
| **SdOnlyRouter** | Custom | SD UDP endpoints, multiplexer, task scheduling | Implements ServiceRouter; forwards to event module |
| **SdFacade** | Custom | Protocol translation, client routing | Bridges clients ↔ ServiceManager; runs on multiplexer thread |
| **EventModuleClient** | Custom | Event module communication | Sends routing commands; thread-safe wrapper |

---

## Running the Daemon

```bash
# Build
bazel build //experimental/someip_sd:someip_sd_daemon

# Run with configuration file
./bazel-bin/experimental/someip_sd/someip_sd_daemon <path-to-config.json>

# In a test environment with event module
bazel test //experimental/someip_sd/test:someip_sd_docker_test
```

**Prerequisites**:
- lg-someip configuration JSON file with network device and service definitions
- Event module running (or willingly accept routing commands being dropped)
- UDP port 30491 available for SD multicast

---

## See Also

- [README.md](../README.md) - Design overview and architecture diagrams
- [sd_protocol.h](../protocol/sd_protocol.h) - Client protocol specification
- [event_module_protocol.h](../protocol/event_module_protocol.h) - Event module routing protocol
- https://github.com/leaningtech/lg-someip - upstream reference implementation
