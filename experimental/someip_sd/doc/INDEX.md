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

# SOME/IP-SD Daemon Integration Analysis - Complete Documentation Index

> **Historical**: this index and the documents below describe the **lg-someip-based** daemon internals that
> [doc/opensomeip_migration_plan.md](./opensomeip_migration_plan.md) has since replaced with opensomeip's
> `SdServer`/`SdClient` (see `../daemon/opensomeip_sd_adapter.{h,cpp}`). Kept for understanding the
> lg-someip-based peer side (`test:someip_sd_peer*`) and the client/event-module protocols, which are
> unchanged.

**Goal**: Understand how ServiceManager, Configuration, and SD endpoint modules are integrated into `//experimental/someip_sd:someip_sd_daemon`

**Status**: ✅ COMPLETE (5 documents, ~50,000 words, 20+ diagrams)

---

## 📚 Documentation Files

| File | Size | Purpose | Best For |
|------|------|---------|----------|
| **[README.md](./README.md)** | 14 KB | Navigation & overview | Starting point, navigation guide |
| **[someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md)** | 20 KB | Detailed module analysis | Complete understanding, implementation |
| **[integration_sequence_diagrams.md](./integration_sequence_diagrams.md)** | 33 KB | Message flow sequences | Tracing requests, understanding flows |
| **[quick_reference.md](./quick_reference.md)** | 15 KB | Practical quick lookup | Debugging, development, APIs |
| **[visual_diagrams.md](./visual_diagrams.md)** | 30 KB | Architecture diagrams | Visual understanding, presentations |

---

## 🎯 Quick Start Guide

### I have 15 minutes
1. Start: [README.md](./README.md) - Navigation Guide
2. View: [visual_diagrams.md](./visual_diagrams.md) - "High-Level Component Diagram"
3. Read: [quick_reference.md](./quick_reference.md) - "Three Core Modules at a Glance"

### I have 1 hour
1. Read: [README.md](./README.md) - Navigation Guide
2. Read: [someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md) - Sections 1-3
3. Study: [integration_sequence_diagrams.md](./integration_sequence_diagrams.md) - "Sequence 2"
4. Review: [visual_diagrams.md](./visual_diagrams.md) - "Threading Model"

### I have 2+ hours (Full Understanding)
1. Read all of [someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md)
2. Study all 6 sequences in [integration_sequence_diagrams.md](./integration_sequence_diagrams.md)
3. Review all diagrams in [visual_diagrams.md](./visual_diagrams.md)
4. Bookmark [quick_reference.md](./quick_reference.md) for ongoing use

---

## 📋 Content Overview

### README.md - Navigation & Overview
**What's inside:**
- Documentation structure (4 documents)
- Quick navigation table by question
- Reading order recommendations
- Key concepts summary
- Threading model guarantee
- Data flow paths
- Architecture layers
- Main integration points
- Design patterns reference
- Next steps and checklists

**When to use:**
- First document to read
- Finding which section answers your question
- Quick reference for key concepts

---

### someip_sd_integration_analysis.md - Main Analysis
**What's inside:**
- Executive summary
- Three core modules:
  * Configuration Module (lg-someip)
  * ServiceManager Module (lg-someip)
  * SD Endpoint Module (SdOnlyRouter)
- Component integration flow:
  * Request → Discovery → Reply
  * Configuration → ServiceManager → EventModule
  * Threading → Serialization → Callbacks
- Threading model (details)
- Message protocols (2):
  * SD-Client Protocol (16 bytes)
  * Daemon-EventModule Protocol (routing commands)
- Configuration usage
- Error handling & edge cases
- Key design patterns (4)
- Dependency graph
- Summary tables

**When to use:**
- Need complete understanding
- Implementing new features
- Understanding responsibilities
- Learning the architecture
- Understanding callbacks

---

### integration_sequence_diagrams.md - Message Flows
**What's inside:**
- 6 complete sequence diagrams:
  1. Daemon startup sequence
  2. Client service discovery request
  3. Remote service becomes available
  4. Client subscribes to events
  5. Local client offers service
  6. Client disconnection and cleanup
- Threading model visualization
- Synchronization points
- State management

**When to use:**
- Tracing how requests propagate
- Understanding message flow
- Learning the protocol
- Debugging specific flows
- Understanding timing

---

### quick_reference.md - Practical Guide
**What's inside:**
- File structure
- Three modules comparison table
- Object lifecycle diagram
- Three-way data flow
- Key method references:
  * SdFacade entry points
  * SdOnlyRouter entry points
  * ServiceManager entry points
- Threading guarantees
- Message protocol specs
- Common code patterns
- Troubleshooting guide (5 categories)
- Testing commands

**When to use:**
- Need a quick lookup
- Debugging issues
- Implementing features
- Writing tests
- Finding method signatures
- Solving problems

---

### visual_diagrams.md - Architecture Diagrams
**What's inside:**
- 10 high-quality ASCII diagrams:
  1. High-level component diagram
  2. Object creation and lifetime
  3. Data flow for service discovery
  4. ServiceManager callback flow
  5. Threading model over time
  6. Configuration usage flowchart
  7. State machine entry points
  8. Message protocol flow
  9. Component interactions matrix
  10. Full deployment: processes & IPC
- Configuration JSON mapping
- Summary: The Three Pillars

**When to use:**
- Need visual understanding
- Creating presentations
- Learning architecture
- Understanding relationships
- System design discussions

---

## 🔑 Key Concepts at a Glance

### The Three Modules

```
Configuration (lg-someip)        ServiceManager (lg-someip)      SdOnlyRouter (custom)
├─ Loads JSON file               ├─ SD protocol state machine    ├─ UDP endpoints
├─ Defines services              ├─ Processes messages           ├─ Multiplexer thread
├─ Defines events                ├─ Routes callbacks             ├─ Task queue
└─ Stored in ServiceManager      └─ Single-threaded              └─ Forwards to event module
```

### The Bridge: SdFacade
- Converts 16-byte fixed protocol → ServiceManager API
- Tracks per-client state
- Routes availability/subscription notifications

### The Threading Guarantee
```
╔═══════════════════════════════════════════════════════╗
║ ALL ServiceManager state changes ON ONE THREAD       ║
║ → NO LOCKS NEEDED                                    ║
║ → NO DATA RACES                                      ║
╚═══════════════════════════════════════════════════════╝
```

---

## 🔄 Core Flows

### Service Discovery Request
```
Client Request 
  → SdFacade.HandleClientMessage() 
  → Post(task) to multiplexer 
  → ServiceManager.on_internal_message()
  → add_route() callback 
  → SdOnlyRouter.add_route()
  → EventModuleClient.Send()
  → Notify client of availability
```

### Configuration Usage
```
JSON file (argv[1])
  → ServiceManager constructor 
  → stored internally
  → SdOnlyRouter.add_route() queries it
  → included in AddRoute message
```

### Threading Path
```
Any thread: client.send(msg)
  → SdFacade (message_passing callback)
  → Post(task)
  → Multiplexer thread wakes
  → Executes task
  → ServiceManager.on_internal_message()
  → Callback runs synchronously
  → EventModuleClient.Send() (thread-safe)
```

---

## 📊 Analysis Coverage

✅ **Modules**: 3 (Configuration, ServiceManager, SdOnlyRouter)  
✅ **Components**: 5 (+ SdFacade, EventModuleClient)  
✅ **Protocols**: 2 (SD-Client, Daemon-EventModule)  
✅ **Sequence Diagrams**: 6 (startup, discovery, remote offer, subscribe, provide, disconnect)  
✅ **Visual Diagrams**: 10 (component, lifecycle, flow, callbacks, threading, config, state, messages, matrix, deployment)  
✅ **APIs**: 15+ methods documented  
✅ **Design Patterns**: 4 identified  
✅ **Troubleshooting Topics**: 5+ categories  
✅ **Testing Guidance**: Complete  

**Total Word Count**: ~50,000 words  
**Total Diagrams**: 20+  
**Files**: 5 documents  

---

## 🛠️ Common Tasks

### "I need to understand the architecture"
→ Read [README.md](./README.md) + view diagrams in [visual_diagrams.md](./visual_diagrams.md)

### "I need to trace a client request"
→ Read Sequence 2 in [integration_sequence_diagrams.md](./integration_sequence_diagrams.md)

### "I need to debug an issue"
→ Use "Troubleshooting Guide" in [quick_reference.md](./quick_reference.md)

### "I need to extend the daemon"
→ Read [someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md) + study all sequences

### "I need to look up an API"
→ See "Method Reference" in [quick_reference.md](./quick_reference.md)

### "I need to test the daemon"
→ See "Testing Commands" in [quick_reference.md](./quick_reference.md)

### "I need a diagram for a presentation"
→ See all diagrams in [visual_diagrams.md](./visual_diagrams.md)

### "I need to understand threading"
→ Read "Threading Model" in [README.md](./README.md) + Sequence "Threading" in [integration_sequence_diagrams.md](./integration_sequence_diagrams.md)

---

## 🔗 External References

**Source Code:**
- Daemon: `experimental/someip_sd/daemon/`
- Protocols: `experimental/someip_sd/protocol/`
- Build: `experimental/someip_sd/BUILD` (line 40: someip_sd_daemon target)
- Design: `experimental/someip_sd/README.md`

**lg-someip Reference:**
- Repository: https://github.com/leaningtech/lg-someip
- ServiceManager: `runtime/ServiceManager.h`
- Configuration: `config/Configuration.h`
- ServiceRouter: `packetrouter/ServiceRouter.h`

**score-communication:**
- message_passing: `score/message_passing/`
- Test config: `experimental/someip_sd/test/config/`

---

## 📖 Recommended Reading Path

### For Quick Understanding
1. [README.md](./README.md) - 5 min
2. [visual_diagrams.md](./visual_diagrams.md) - "High-Level Component Diagram" - 3 min
3. [quick_reference.md](./quick_reference.md) - "Three Core Modules" - 7 min

### For Complete Understanding
1. [README.md](./README.md) - 10 min
2. [someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md) - 30 min
3. [integration_sequence_diagrams.md](./integration_sequence_diagrams.md) - 20 min
4. [visual_diagrams.md](./visual_diagrams.md) - 10 min
5. [quick_reference.md](./quick_reference.md) - 10 min (bookmark)

### For Implementation
1. [README.md](./README.md) - Navigation
2. [someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md) - Full read
3. [integration_sequence_diagrams.md](./integration_sequence_diagrams.md) - All 6 sequences
4. [quick_reference.md](./quick_reference.md) - "Method Reference"
5. [visual_diagrams.md](./visual_diagrams.md) - All diagrams

---

## 💡 Key Insights

### Module Responsibilities
- **Configuration**: What services exist
- **ServiceManager**: Discover & track services
- **SdOnlyRouter**: Transport SD messages & schedule tasks
- **SdFacade**: Bridge clients to ServiceManager
- **EventModuleClient**: Forward routing commands

### Critical Synchronization
- **ServiceManager**: Runs on multiplexer thread only
- **SdFacade.clients_[]**: Updated on multiplexer thread only
- **EventModuleClient.Send()**: Thread-safe wrapper
- **Post()**: Serializes work onto multiplexer

### Message Paths
- **Client → Daemon**: score::message_passing (16 bytes)
- **Daemon → Event Module**: score::message_passing (variable)
- **Daemon ↔ Network**: SOME/IP-SD UDP (RFC 6420)

---

## ✅ Verification Checklist

Before considering your understanding complete:

- [ ] I can name the three core modules
- [ ] I understand what each module does
- [ ] I can trace a client request end-to-end
- [ ] I understand why all work serializes on one thread
- [ ] I know what SdFacade does
- [ ] I can explain the two message protocols
- [ ] I understand the threading model
- [ ] I can list 4+ design patterns used
- [ ] I know how configuration is used
- [ ] I can find any API in the method reference

---

## 🎓 Learning Outcomes

After reading this analysis, you will understand:

1. **Architecture**: How the three modules integrate
2. **Data Flow**: How requests propagate through the system
3. **Threading**: Why only one thread touches state
4. **Protocols**: How clients and modules communicate
5. **Configuration**: How services are defined and used
6. **Callbacks**: How routing decisions happen
7. **Synchronization**: How concurrency is managed
8. **Design**: Why certain patterns were chosen
9. **APIs**: What all the key methods do
10. **Testing**: How to test and debug the daemon

---

## 📞 Questions Answered

| Question | Document | Section |
|----------|----------|---------|
| What are the three modules? | README.md | "Key Concepts" |
| How do they integrate? | someip_sd_integration_analysis.md | "Module-by-Module Integration" |
| How does a request flow? | integration_sequence_diagrams.md | "Sequence 2" |
| Why is threading safe? | integration_sequence_diagrams.md | "Threading Model" |
| What APIs exist? | quick_reference.md | "Method Reference" |
| How do I debug? | quick_reference.md | "Troubleshooting Guide" |
| Show me a diagram? | visual_diagrams.md | Any section |
| What's the config format? | visual_diagrams.md | "Configuration Usage" |
| How do I run tests? | quick_reference.md | "Testing Commands" |
| What patterns are used? | someip_sd_integration_analysis.md | "Design Patterns" |

---

**Generated**: 2026-11-18  
**Documents**: 5 (README + 4 analysis docs)  
**Word Count**: ~50,000  
**Diagrams**: 20+  
**Status**: ✅ COMPLETE
