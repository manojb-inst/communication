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

# SOME/IP-SD Daemon Integration Analysis - Complete Documentation

**Goal**: Understand how ServiceManager, Configuration, and SD endpoint modules are integrated into the someipsd module (`//experimental/someip_sd:someip_sd_daemon`)

**Repository**: score-communication (experimental/someip_sd)  
**Analysis Date**: 2026-11-18

---

## 📚 Documentation Structure

This analysis is split into four comprehensive documents, each covering different aspects:

### 1. **[someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md)** - Main Integration Document
   - **Complete breakdown** of the three core modules:
     - Configuration Module (lg-someip)
     - ServiceManager Module (lg-someip)
     - SD Endpoint Module (SdOnlyRouter)
   - **Integration points** and how they interact
   - **Request/Reply flows** with detailed call chains
   - **Configuration usage** throughout the daemon
   - **Dependency graph** showing all relationships
   - **Summary tables** of all APIs and responsibilities
   
   **Best for**: Understanding the overall architecture and component responsibilities

### 2. **[integration_sequence_diagrams.md](./integration_sequence_diagrams.md)** - Detailed Message Flows
   - **6 complete sequence diagrams** showing:
     1. Daemon startup sequence
     2. Client service discovery request
     3. Remote service becoming available
     4. Client subscribing to events
     5. Local client offering service
     6. Client disconnection and cleanup
   - **Threading model** and synchronization guarantees
   - **State management** across all components
   - **Task scheduling** and reentrancy prevention

   **Best for**: Tracing specific request flows and understanding concurrency

### 3. **[quick_reference.md](./quick_reference.md)** - Practical Quick Reference
   - **File structure** quick lookup
   - **Three-module comparison** table
   - **Object lifecycle** diagram
   - **Method reference** tables (all APIs)
   - **Threading guarantees** simplified
   - **Message protocol** specifications
   - **Troubleshooting guide**
   - **Testing commands**

   **Best for**: Quick lookups, debugging, and practical development tasks

### 4. **[visual_diagrams.md](./visual_diagrams.md)** - ASCII Architecture Diagrams
   - **10 high-quality ASCII diagrams**:
     1. High-level component diagram
     2. Object creation and lifetime
     3. Data flow for service discovery
     4. ServiceManager callback flow
     5. Threading model over time
     6. Configuration usage flowchart
     7. State machine entry points
     8. Message protocol flow
     9. Component interactions matrix
     10. Full deployment: processes and IPC
   - **Configuration JSON mapping**
   - **Summary: The Three Pillars**

   **Best for**: Visual learners and understanding system architecture at a glance

---

## 🎯 Quick Navigation

**I want to understand...**

| Question | Document | Section |
|----------|----------|---------|
| How do the three modules connect? | [Main Analysis](./someip_sd_integration_analysis.md) | "Module-by-Module Integration" |
| How does a client request propagate? | [Sequence Diagrams](./integration_sequence_diagrams.md) | "Sequence 2: Client Requests Service" |
| How does threading work? | [Sequence Diagrams](./integration_sequence_diagrams.md) | "Threading: How Everything Serializes" |
| What's the exact API? | [Quick Reference](./quick_reference.md) | "Key Method Reference" |
| Where's the code? | [Integration Analysis](./someip_sd_integration_analysis.md) | "File Structure" |
| How do I debug this? | [Quick Reference](./quick_reference.md) | "Troubleshooting Guide" |
| Show me a diagram | [Visual Diagrams](./visual_diagrams.md) | Any section (10 diagrams) |
| How do I test this? | [Quick Reference](./quick_reference.md) | "Testing Commands" |

---

## 🔑 Key Concepts

### The Three Modules

1. **Configuration** (lg-someip)
   - Loaded from JSON file (passed as argv[1])
   - Defines all SOME/IP service instances, events, network device
   - Stored inside ServiceManager
   - Queried by SdOnlyRouter when processing routing callbacks

2. **ServiceManager** (lg-someip)
   - SOME/IP-SD protocol state machine
   - Processes messages from local clients and remote network
   - Calls ServiceRouter callbacks when state changes
   - **All calls serialized on multiplexer thread**

3. **SdOnlyRouter** (custom)
   - Implements `lgsomeip::ServiceRouter` interface
   - Manages UDP multicast/unicast SD endpoints
   - Owns multiplexer thread
   - Forwards routing decisions to event module

### The Bridge: SdFacade

- Bridges fixed-size 16-byte `score::message_passing` protocol with ServiceManager
- Manages per-client state (available services, subscriptions, offered services)
- Encodes/decodes messages
- Routes availability and subscription notifications

### Threading Model

```
┌─────────────────────────────────────────────────────────┐
│ ALL ServiceManager and SdFacade state mutations happen  │
│ on ONE thread: the multiplexer thread                   │
│ → NO LOCKS NEEDED inside these modules                  │
└─────────────────────────────────────────────────────────┘
```

**How it works**:
- Clients call `SdFacade` from any thread
- SdFacade `Post()`s work to multiplexer
- Multiplexer runs tasks one-at-a-time
- ServiceManager callbacks run synchronously on multiplexer
- Event module client is thread-safe wrapper

---

## 📊 Data Flow Summary

### Service Discovery Request Path

```
Client Request (message_passing)
    ↓
SdFacade.HandleClientMessage() [any thread]
    ↓
Post(task) → multiplexer queue
    ↓ [on multiplexer thread]
Encode to internal SD message
    ↓
ServiceManager.on_internal_message()
    ↓ [state machine processes]
ServiceRouter callbacks (add_route, etc.)
    ↓
SdOnlyRouter.add_route()
    ↓
EventModuleClient.Send() → event module
    ↓
send_internal_message() callback
    ↓
SdFacade.HandleServiceManagerMessage()
    ↓
Notify client async (message_passing)
```

### Configuration Usage Path

```
JSON config file
    ↓ [argv[1]]
ServiceManager constructor
    ↓
Configuration object stored internally
    ↓ [when add_route called]
SdOnlyRouter.add_route()
    ↓
Query Configuration for event list
    ↓
EventModuleClient.Send(AddRoute with events)
```

---

## 🏗️ Architecture Layers

```
                        Clients (message_passing)
                                 ↓
                            ┌─────────────┐
                            │  SdFacade   │ (Protocol bridge)
                            └─────────────┘
                                 ↓
                      ┌──────────────────────┐
        ┌─────────────┤  Multiplexer Thread  │──────────────┐
        │             │   (SdOnlyRouter)     │              │
        │             └──────────────────────┘              │
        │                      ↓                             │
        │             Post(task) queue                      │
        │             Task execution                        │
        │                                                   │
        ↓                      ↓                             ↓
   Configuration      ServiceManager          EventModuleClient
   (from JSON)        (SD state machine)       (to event module)
                           ↓
                      UDP 30491 (SD)
```

---

## 🔄 Main Integration Points

### 1. Configuration → ServiceManager
- **When**: ServiceManager constructor
- **How**: Loads JSON file, creates Configuration object
- **What**: Service registry, event definitions

### 2. ServiceManager ↔ SdOnlyRouter
- **When**: ServiceManager needs to send messages or callbacks
- **How**: ServiceRouter interface callbacks
- **What**: add_route, remove_route, send_external_sd_message, etc.

### 3. SdOnlyRouter ↔ EventModuleClient
- **When**: Routing decision made (add_route callback)
- **How**: EventModuleClient.Send(AddRoute/Remove/etc.)
- **What**: Routing commands forwarded to event module

### 4. SdFacade ↔ ServiceManager
- **When**: Client sends request or ServiceManager sends reply
- **How**: Post() for requests, InternalMessageHandler callback for replies
- **What**: Protocol encoding/decoding, client state tracking

---

## 💡 Key Design Patterns

| Pattern | Purpose | Location |
|---------|---------|----------|
| **Façade** | Bridge incompatible interfaces | SdFacade |
| **Service Router Injection** | Decouple state machine from transport | ServiceManager constructor |
| **Callback + Post** | Avoid deadlocks and reentrancy | SdOnlyRouter.Post() |
| **Task Queue + Pipe** | Wake multiplexer without sleeping | SdOnlyRouter task_pipe |
| **Thread-Safe Wrapper** | Allow multi-threaded sends | EventModuleClient |
| **Single-Threaded Serialization** | Eliminate locking overhead | Multiplexer thread |

---

## 🧵 Threading Guarantees

```
┌─────────────────────────────────┬─────────────────────────────────┐
│ ServiceManager thread safety    │ SdFacade thread safety          │
├─────────────────────────────────┼─────────────────────────────────┤
│ All calls on multiplexer thread │ All client state access on      │
│ → No mutex needed               │ multiplexer thread              │
│ → No data races                 │ → No mutex needed               │
│                                 │ → No data races                 │
│ Callbacks run synchronously     │ Notify() sends async messages   │
│ → Reentrancy impossible         │ → Clients don't block each      │
│ → No task nesting               │   other                         │
└─────────────────────────────────┴─────────────────────────────────┘
```

---

## 📋 Checklists

### Understanding the Daemon

- [ ] Read the high-level component diagram (visual_diagrams.md)
- [ ] Understand the three modules (integration_analysis.md)
- [ ] Trace a service discovery request (sequence_diagrams.md)
- [ ] Review the threading model (sequence_diagrams.md)
- [ ] Check the message protocols (quick_reference.md)

### Debugging an Issue

- [ ] Check "event module not reachable" message in logs
- [ ] Verify UDP port 30491 is available
- [ ] Check Configuration JSON is valid
- [ ] Trace which thread the work is on
- [ ] Review the troubleshooting guide (quick_reference.md)

### Extending the Daemon

- [ ] Add new service to Configuration JSON
- [ ] Understand ServiceManager callbacks (integration_analysis.md)
- [ ] Check how to forward routing commands (integration_analysis.md)
- [ ] Review threading model for new code (sequence_diagrams.md)
- [ ] Test with sequence diagrams as reference (sequence_diagrams.md)

---

## 🔗 External References

- **Source Code**: 
  - Daemon: `experimental/someip_sd/daemon/`
  - Protocols: `experimental/someip_sd/protocol/`
  - Design: `experimental/someip_sd/README.md`

- **lg-someip Reference**:
  - Repository: https://github.com/leaningtech/lg-someip
  - ServiceManager: `runtime/ServiceManager.h`
  - Configuration: `config/Configuration.h`
  - ServiceRouter: `packetrouter/ServiceRouter.h`

- **score-communication**:
  - message_passing: `score/message_passing/`
  - Test config: `experimental/someip_sd/test/config/`

---

## 📖 Reading Order Recommendations

### For Quick Understanding (15 minutes)
1. Visual diagram: "Component Diagram" (visual_diagrams.md)
2. Quick reference: "Three Core Modules at a Glance" (quick_reference.md)
3. Quick reference: "Object Lifecycle" (quick_reference.md)

### For Complete Understanding (1 hour)
1. Main analysis: "Executive Summary" (integration_analysis.md)
2. Main analysis: "Module-by-Module Integration" (integration_analysis.md)
3. Sequence diagrams: "Sequence 2: Client Requests Service" (sequence_diagrams.md)
4. Visual diagrams: "Threading Model" (visual_diagrams.md)

### For Implementation/Extension (2 hours)
1. Quick reference: "Three-Way Data Flow" (quick_reference.md)
2. Main analysis: "Component Integration Flow" (integration_analysis.md)
3. Sequence diagrams: All 6 sequences (integration_sequence_diagrams.md)
4. Quick reference: "Method Reference" (quick_reference.md)
5. Main analysis: "Key Design Patterns" (integration_analysis.md)

### For Debugging (30 minutes)
1. Quick reference: "Troubleshooting Guide" (quick_reference.md)
2. Sequence diagrams: Relevant sequence (integration_sequence_diagrams.md)
3. Main analysis: "Error Handling & Edge Cases" (integration_analysis.md)

---

## 🎓 Key Takeaways

### Module Responsibilities

| Module | Key Responsibility |
|--------|-------------------|
| **Configuration** | Define what services exist |
| **ServiceManager** | Discover and track services |
| **SdOnlyRouter** | Transport SD messages & schedule tasks |
| **SdFacade** | Bridge clients to ServiceManager |
| **EventModuleClient** | Forward routing commands to event module |

### Critical Synchronization Points

| Point | Thread | Protection |
|-------|--------|-----------|
| `ServiceManager` calls | Multiplexer | Single thread |
| `SdFacade.clients_[]` | Multiplexer | Single thread |
| `EventModuleClient.Send()` | Any | Atomic state |
| `SdOnlyRouter.Post()` | Any | Mutex-protected queue |

### Message Paths

| Direction | Protocol | Format |
|-----------|----------|--------|
| Client → Daemon | score::message_passing | 16-byte fixed |
| Daemon → Event Module | score::message_passing | Variable events[] |
| Daemon ↔ Network | SOME/IP-SD UDP | RFC 6420 |
| Daemon → Client | score::message_passing Notify | 16-byte fixed |

---

## 📝 Notes

- This analysis was created by examining the source code at:
  - `experimental/someip_sd/daemon/`
  - `experimental/someip_sd/protocol/`
  - `experimental/someip_sd/BUILD` (line 40: someip_sd_daemon target)

- The daemon is **experimental** and not part of the production product
- Reference lg-someip stack: https://github.com/leaningtech/lg-someip
- All diagrams are ASCII art for easy reading in text editors and version control

---

**Last Updated**: 2026-11-18  
**Documents**: 4 (integration_analysis.md, integration_sequence_diagrams.md, quick_reference.md, visual_diagrams.md)  
**Word Count**: ~50,000 words total  
**Diagrams**: 20+ ASCII diagrams
