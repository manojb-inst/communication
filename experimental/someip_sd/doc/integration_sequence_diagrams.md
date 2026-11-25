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

# SOME/IP-SD Daemon - Integration Sequence Diagrams

## Sequence 1: Daemon Startup

```
┌──────────┐    ┌────────────────────┐    ┌──────────────┐    ┌────────────┐
│  main()  │    │EventModuleClient   │    │SdOnlyRouter  │    │ServiceMgr  │
└──┬───────┘    └────────┬───────────┘    └──────┬───────┘    └─────┬──────┘
   │                     │                        │                  │
   │ new EventModuleClient()                      │                  │
   ├────────────────────►│                        │                  │
   │                     │ Connect (bg retry)     │                  │
   │                     ◄──────────────────────┐ │                  │
   │                     │ (tries every 100ms)  │ │                  │
   │◄────────────────────┤ if timeout=2s        │ │                  │
   │                     │                      │ │                  │
   │ new SdOnlyRouter(&event_module)            │ │                  │
   ├────────────────────────────────────────────►│                  │
   │◄────────────────────────────────────────────┤                  │
   │                                             │                  │
   │ new ServiceManager("config.json", router)  │                  │
   ├─────────────────────────────────────────────────────────────► │
   │                     │                      │ loads config   │  │
   │                     │                      │                │  │
   │◄─────────────────────────────────────────────────────────────┤
   │                                             │                  │
   │ router->SetServiceManager(&service_mgr)   │                  │
   ├────────────────────────────────────────────► service_manager_  │
   │                                             │                  │
   │ new SdFacade(service_manager, router)      │                  │
   │  (SdFacade creates message_passing server)  │                  │
   │                                             │                  │
   │ service_manager.init()                     │                  │
   ├─────────────────────────────────────────────────────────────► │
   │   [creates config objects]                 │                  │
   │◄─────────────────────────────────────────────────────────────┤
   │                                             │                  │
   │ service_manager.start()                    │                  │
   ├─────────────────────────────────────────────────────────────► │
   │   [starts internal state machine]          │                  │
   │◄─────────────────────────────────────────────────────────────┤
   │                                             │                  │
   │ facade.Start()                              │                  │
   ├─────────────────────────────────────────────────────────────► │
   │   [registers message_passing listener]     │                  │
   │◄─────────────────────────────────────────────────────────────┤
   │                                             │                  │
   └─ Daemon running, waiting for signals       │                  │
      (all future work runs on multiplexer thread inside SdOnlyRouter)
```

---

## Sequence 2: Client Requests Service (FindService)

```
┌─────────┐    ┌─────────────────┐    ┌────────────────┐    ┌──────────────┐
│ Client  │    │   SdFacade      │    │SdOnlyRouter    │    │ServiceManager│
└────┬────┘    └────────┬────────┘    └────────┬───────┘    └──────┬───────┘
     │                  │                      │                   │
     │ SendWaitReply    │                      │                   │
     │ Register(0x01)   │                      │                   │
     ├─────────────────►│                      │                   │
     │                  │ Post(task)           │                   │
     │                  ├─────────────────────►│                   │
     │                  │                      │ RunPostedTasks()  │
     │                  │                      │ [execute task]    │
     │                  │                      │                   │
     │                  │                      │ encodes as        │
     │                  │                      │ internal SD msg   │
     │                  │                      │                   │
     │                  │                      ├──────────────────►│
     │                  │                      │ on_internal_message()
     │                  │                      │                   │
     │                  │                      │◄──────────────────┤
     │                  │                      │ [state machine    │
     │                  │                      │  processes]       │
     │                  │                      │                   │
     │                  │◄─────────────────────┤ send_internal_message()
     │                  │ callback w/ reply    │ (assigned client_id)
     │                  │                      │                   │
     │◄─────────────────┤ Reply: Register      │                   │
     │ client_id=0x0101 │      (assigned)      │                   │
     │                  │                      │                   │
     │                  │                      │                   │
     │ SendWaitReply    │                      │                   │
     │ RequestService   │                      │                   │
     │ (0x2345/0x0001)  │                      │                   │
     ├─────────────────►│                      │                   │
     │                  │ Post(task)           │                   │
     │                  ├─────────────────────►│                   │
     │                  │                      │ encodes FindService│
     │                  │                      │                   │
     │                  │                      ├──────────────────►│
     │                  │                      │ on_internal_message()
     │                  │                      │   [processes &    │
     │                  │                      │    state machine  │
     │                  │                      │    may send       │
     │                  │                      │    FindService]   │
     │                  │                      │                   │
     │                  │◄─────────────────────┤ send_internal_message()
     │                  │ reply: service found │                   │
     │◄─────────────────┤ or not found         │                   │
     │                  │                      │                   │
```

---

## Sequence 3: Remote Service Becomes Available

```
┌─────────┐    ┌────────────────┐    ┌──────────────┐    ┌────────────────┐    ┌────────────┐
│Network  │    │ SdOnlyRouter   │    │ServiceManager│    │  SdFacade      │    │   Client   │
└────┬────┘    └────────┬───────┘    └──────┬───────┘    └────────┬───────┘    └─────┬──────┘
     │                  │                   │                     │                   │
     │ SOME/IP-SD       │                   │                     │                   │
     │ OfferService     │                   │                     │                   │
     │ 0x1234/0x5678    │                   │                     │                   │
     ├─────────────────►│                   │                     │                   │
     │                  │ on_message()      │                     │                   │
     │                  │ [receive on       │                     │                   │
     │                  │  UDP endpoint]    │                     │                   │
     │                  │                   │                     │                   │
     │                  ├──────────────────►│                     │                   │
     │                  │ on_external_message()                   │                   │
     │                  │                   │                     │                   │
     │                  │                   ├────┐                │                   │
     │                  │                   │    │ [processes     │                   │
     │                  │                   │    │  SOME/IP-SD    │                   │
     │                  │                   │    │  protocol]     │                   │
     │                  │                   │◄───┘                │                   │
     │                  │                   │                     │                   │
     │                  │◄──────────────────┤                     │                   │
     │                  │ add_route()       │                     │                   │
     │                  │ callback          │                     │                   │
     │                  │ [extracts event   │                     │                   │
     │                  │  list from config │                     │                   │
     │                  │  and app info]    │                     │                   │
     │                  │                   │                     │                   │
     │                  ├──┐                │                     │                   │
     │                  │  │ Checks         │                     │                   │
     │                  │  │ if app_id==0   │                     │                   │
     │                  │  │ (remote offer) │                     │                   │
     │                  │◄─┘                │                     │                   │
     │                  │                   │                     │                   │
     │                  │ send AddRoute      │                     │                   │
     │                  │ to event_module    │                     │                   │
     │                  │ [via              │                     │                   │
     │                  │  message_passing] │                     │                   │
     │                  │                   │                     │                   │
     │                  │                   │   ┌──────────────┐  │                   │
     │                  │                   │   │  notify      │  │                   │
     │                  │                   │   │  clients who │  │                   │
     │                  │                   │   │  requested   │  │                   │
     │                  │◄──────────────────┤   │  service     │  │                   │
     │                  │send_internal_message()│              │  │                   │
     │                  │ [Availability     │   └──────────────┘  │                   │
     │                  │  = AVAILABLE]     │                     │                   │
     │                  │                   │                     │                   │
     │                  │                   │   ├────────────────►│                   │
     │                  │                   │   │HandleServiceManagerMessage()        │
     │                  │                   │   │ [extracts client_id]               │
     │                  │                   │   │                 │                   │
     │                  │                   │   │                 ├──────────────────►│
     │                  │                   │   │                 │ Notify(Availability)
     │                  │                   │   │                 │ service available │
     │                  │                   │   │                 │◄──────────────────┤
     │                  │                   │   │                 │ Client receives  │
     │                  │                   │   │                 │ availability     │
     │                  │                   │   │                 │                   │
```

---

## Sequence 4: Client Subscribes to Events

```
┌─────────┐    ┌─────────────────┐    ┌────────────────┐    ┌──────────────┐
│ Client  │    │   SdFacade      │    │SdOnlyRouter    │    │ServiceManager│
└────┬────┘    └────────┬────────┘    └────────┬───────┘    └──────┬───────┘
     │                  │                      │                   │
     │ SendWaitReply    │                      │                   │
     │ Subscribe(svc,   │                      │                   │
     │  inst, evtgrp)   │                      │                   │
     ├─────────────────►│                      │                   │
     │                  │ Post(task)           │                   │
     │                  ├─────────────────────►│                   │
     │                  │                      │ encodes as        │
     │                  │                      │ internal SD msg   │
     │                  │                      │                   │
     │                  │                      ├──────────────────►│
     │                  │                      │ on_internal_message()
     │                  │                      │                   │
     │                  │                      │◄──────────────────┤
     │                  │                      │ add_subscribe_route()
     │                  │                      │ [routing callback]│
     │                  │                      │                   │
     │                  │                      ├──┐                │
     │                  │                      │  │ Checks if      │
     │                  │                      │  │ local or remote│
     │                  │                      │  │ subscriber     │
     │                  │                      │◄─┘                │
     │                  │                      │                   │
     │                  │                      │ send AddSubscription
     │                  │                      │ to event_module   │
     │                  │                      │ [per event_id]    │
     │                  │                      │                   │
     │                  │                      ├──────────────────►│
     │                  │                      │ [sends SubscribeAck]
     │                  │                      │                   │
     │                  │◄─────────────────────┤ send_internal_message()
     │                  │ SubscribeAck         │ [from state machine]
     │                  │ callback             │                   │
     │◄─────────────────┤ [SubscriptionState   │                   │
     │ Subscribed (ACK) │  = ACKNOWLEDGED]    │                   │
     │                  │                      │                   │
     │                  │                      │ [Future events    │
     │                  │                      │  route via event  │
     │                  │                      │  module's LoLa    │
     │                  │                      │  proxy]           │
     │                  │                      │                   │
```

---

## Sequence 5: Local Client Offers Service

```
┌─────────┐    ┌─────────────────┐    ┌────────────────┐    ┌──────────────┐    ┌────────────────┐
│ Client  │    │   SdFacade      │    │SdOnlyRouter    │    │ServiceManager│    │  EventModule   │
└────┬────┘    └────────┬────────┘    └────────┬───────┘    └──────┬───────┘    └────────┬───────┘
     │                  │                      │                   │                     │
     │ SendWaitReply    │                      │                   │                     │
     │ OfferService     │                      │                   │                     │
     │ (0x2345/0x0001)  │                      │                   │                     │
     ├─────────────────►│                      │                   │                     │
     │                  │ Post(task)           │                   │                     │
     │                  ├─────────────────────►│                   │                     │
     │                  │                      │ encodes as        │                     │
     │                  │                      │ internal SD       │                     │
     │                  │                      │ OfferService msg  │                     │
     │                  │                      │                   │                     │
     │                  │                      ├──────────────────►│                     │
     │                  │                      │ on_internal_message()                   │
     │                  │                      │                   │                     │
     │                  │                      │◄──────────────────┤                     │
     │                  │                      │ add_route()       │                     │
     │                  │                      │ [app_id != 0]     │                     │
     │                  │                      │                   │                     │
     │                  │                      ├──┐                │                     │
     │                  │                      │  │ extracts       │                     │
     │                  │                      │  │ service info   │                     │
     │                  │                      │  │ and event list │                     │
     │                  │                      │  │ from config    │                     │
     │                  │                      │◄─┘                │                     │
     │                  │                      │                   │                     │
     │                  │                      │ send AddProvidedService               │
     │                  │                      │ [includes events, major version]      │
     │                  │                      ├──────────────────────────────────────►│
     │                  │                      │                   │                   │
     │                  │                      │                   │ ack AddProvidedService
     │                  │                      │                   │                   │
     │                  │◄─────────────────────┤ send_internal_message()              │
     │                  │ reply ACK             │ [OfferService accepted]            │
     │◄─────────────────┤                      │                   │                     │
     │ Offer accepted   │                      │                   │                     │
     │                  │                      │                   │                     │
     │                  │                      ├──────────────────────────────────────► │
     │                  │                      │ [future: SD messages sent to network]  │
     │                  │                      │ [future: notifications go via event]   │
     │                  │                      │                   │                     │
```

---

## Sequence 6: Client Disconnects

```
┌─────────┐    ┌─────────────────┐    ┌────────────────┐    ┌──────────────┐
│ Client  │    │   SdFacade      │    │SdOnlyRouter    │    │ServiceManager│
└────┬────┘    └────────┬────────┘    └────────┬───────┘    └──────┬───────┘
     │                  │                      │                   │
     │ [connection      │                      │                   │
     │  closes]         │                      │                   │
     │                  │                      │                   │
     │◄─────────────────┤ Post(task)           │                   │
     │                  ├─────────────────────►│                   │
     │                  │ HandleClientDisconnect()                │
     │                  │                      │                   │
     │                  │                      ├──────────────────►│
     │                  │                      │ on_disconnected_application()
     │                  │                      │ [state machine cleans up]
     │                  │                      │                   │
     │                  │                      │◄──────────────────┤
     │                  │                      │ [cleanup callbacks:
     │                  │                      │  remove_route(),
     │                  │                      │  remove_subscribe_route()]
     │                  │                      │                   │
     │                  │                      │ send RemoveRoute   │
     │                  │                      │ for offered svc    │
     │                  │                      │                   │
     │                  │                      │ send RemoveSubscription
     │                  │                      │ for subscriptions  │
     │                  │                      │                   │
     │ [cleanup in      │                      │                   │
     │  SdFacade]       │                      │                   │
     │                  │                      │                   │
```

---

## Threading: How Everything Serializes

```
┌─────────────────────────────────────────────────────────────────┐
│                                                                 │
│  OTHER THREADS                        MULTIPLEXER THREAD       │
│  (Any thread)                         (SdOnlyRouter)           │
│                                                                 │
│  client                                                        │
│  .send(Register)   ──┐                                         │
│  .send(Subscribe)  ──┼─► SdFacade                             │
│  .send(Offer)      ──┤   .HandleClientMessage()               │
│                       │   .Post(task) ──────┐                 │
│  event_module          │                     │                 │
│  disconnects ──► SdFacade.HandleClientDisconnect()│           │
│                 .Post(task) ───────────────┐│                 │
│                                              ││                │
│  Network: SD packet ────► SdOnlyRouter      ││                │
│                           .on_message()     ││  Task Queue:  │
│                           [receive on UDP]  ││  ┌───────────┐│
│                                             ││  │ Task 1    ││
│                                             └┼──┤ (Post)    ││
│                                              │  │ Task 2    ││
│                                              │  │ (network) ││
│  Timer (QNX)                                │  │ Task 3    ││
│  .message_passing_set_timer() ──► Post()   │  │ (Post)    ││
│                                             └──┤ ...       ││
│                                                 └───────────┘│
│                                                              │
│                                             RunPostedTasks()│
│                                             [execute all]  │
│                                                              │
│  Multiplexer woken by:                   Each task calls:  │
│  1. Task pipe (Post)                     - ServiceManager  │
│  2. UDP packets                          - Routing APIs    │
│  3. Timers (QNX)                                            │
│                                          ServiceManager    │
│                                          calls back:        │
│                                          - add_route()     │
│                                          - send_internal.. │
│                                          [runs synchronously]
│                                                              │
│                                          Callback triggers: │
│                                          - EventModuleClient│
│                                            .Send() - OK!    │
│                                          - SdFacade callback│
│                                            .Notify() - OK!  │
│                                                              │
└─────────────────────────────────────────────────────────────┘
     All writes to ServiceManager happen on ONE thread
     All writes to SdFacade client state happen on ONE thread
     → NO LOCKS NEEDED inside the multiplexer
```

---

## Key Synchronization Points

```
Post() / RunPostedTasks()
├─ Serializes external work onto multiplexer thread
├─ Used for: client messages, disconnects
└─ Implementation: task queue + pipe to wake epoll

EventModuleClient::Send()
├─ Thread-safe wrapper around message_passing client
├─ Can be called from multiplexer OR callback threads
└─ Silently drops if not connected

InternalMessageHandler callback
├─ Registered by SdFacade
├─ Called by SdOnlyRouter synchronously during Post()
├─ Runs ServiceManager's send_internal_message result
└─ Routes reply back to client

Multiplexer event loop
├─ One thread per SdOnlyRouter
├─ Monitors: SD UDP endpoints, task pipe
├─ Calls: ServiceManager callbacks, Posted tasks
└─ Single serial queue of work
```

---

## State Management

```
SdFacade.clients_
├─ Per-client state (runs only on multiplexer thread)
├─ available: set<(service, instance)>
│  └─ Services this client has seen availability notifications for
├─ subscriptions: vector<Subscription>
│  └─ Events this client is subscribed to + ack status
└─ offered: map<(service, instance), (major, minor)>
   └─ Services this client is offering (needed for StopOffer)

ServiceManager (lg-someip)
├─ Registry of all services (remote & local)
├─ State machine for each peer
├─ Subscription state per event group
└─ All state protected by multiplexer serialization

SdOnlyRouter
├─ Peer state (reboot detection)
├─ Timers (QNX)
├─ Task queue
└─ All protected by appropriate locks (runs on own thread)

EventModuleClient
├─ Connection state (atomic)
└─ Message_passing client (thread-safe)
```
