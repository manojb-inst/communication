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

# SOME/IP-SD Daemon Architecture - Visual Diagrams

## 1. High-Level Component Diagram

```
┌─────────────────────────────────────────────────────────────────────┐
│                        someip_sd_daemon                              │
│                                                                      │
│  ┌────────────────────────────────────────────────────────────────┐ │
│  │                     Multiplexer Thread                          │ │
│  │  (All ServiceManager calls serialized here)                     │ │
│  │                                                                 │ │
│  │  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐          │ │
│  │  │ Configuration│  │ServiceManager│  │ SdOnlyRouter │          │ │
│  │  │ (lg-someip)  │  │  (lg-someip) │  │   (custom)   │          │ │
│  │  │              │  │              │  │              │          │ │
│  │  │• Services    │  │• SD protocol │  │• UDP 30491   │          │ │
│  │  │• Events      │  │• State mach. │  │• Multiplexer │          │ │
│  │  │• Network cfg │  │• Routing cb. │  │• Timers (QNX)│          │ │
│  │  └──────┬───────┘  └──────┬───────┘  └──────┬───────┘          │ │
│  │         │                 │                 │                   │ │
│  │         └─────────────────┴─────────────────┘                   │ │
│  │                      ▲│                                          │ │
│  │                      ││ Serialized via Post()                   │ │
│  │                      │└──────────────────                        │ │
│  └──────────────────────┼─────────────────────────────────────────┘ │
│                         │                                             │
│                         │ InternalMessageHandler                      │
│                         │ callback                                    │
│                         ▼                                             │
│  ┌────────────────────────────────────────────────────────────────┐ │
│  │                      SdFacade                                   │ │
│  │  (Bridges clients ↔ ServiceManager)                            │ │
│  │                                                                 │ │
│  │  • Per-client state (available, subscriptions, offered)        │ │
│  │  • Message encoding/decoding                                   │ │
│  │  • Availability & subscription notification                    │ │
│  └──────┬──────────────────────────┬──────────────────────────────┘ │
│         │                          │                                 │
│         │ message_passing          │ EventModuleClient              │
│         │ server                   │ (thread-safe)                  │
│         │                          │                                 │
└─────────┼──────────────────────────┼─────────────────────────────────┘
          │                          │
          ▼                          ▼
     ┌────────────┐           ┌────────────────────┐
     │   Clients  │           │   Event Module     │
     │  (via      │           │  (LoLa routes,    │
     │  score::   │           │  GenericSkeleton/ │
     │  message_  │           │  Proxy)            │
     │  passing)  │           │                    │
     │            │           │ Receives:          │
     │ • Request  │           │ • AddRoute         │
     │   Service  │           │ • AddSubscription  │
     │ • Subscribe│           │ • AddProvidedSvc   │
     │ • Offer    │           │ • AddRemoteSubcr   │
     └────────────┘           └────────────────────┘
          ▲                           ▲ │
          │                           │ │
          └───────────────────────────┘ │
      Availability/                     │
      Subscription events               │ LoLa samples
      (Notify)                          │ (GenericSkeleton events)
                                        │
                           ┌────────────┴──────────┐
                           │                       │
                           ▼                       ▼
                    ┌────────────────────────────────────┐
                    │  SOME/IP Events                    │
                    │  UDP 30600 (RX), 30620 (TX)        │
                    └────────────────────────────────────┘
                           ▲                       │
                           │                       │
                           └───────────────────────┘
                    LoLa samples to/from
                    GenericSkeleton/Proxy
```

---

## 2. Object Creation and Lifetime

```
main()
  ├─ [Block signals SIGINT, SIGTERM]
  │
  ├─ new EventModuleClient
  │  │  └─ event_module.Connect(2s timeout)
  │  │     └─ [Retries in background if fails]
  │  └─ Lives: duration of program
  │
  ├─ new SdOnlyRouter(&event_module)
  │  │  Members:
  │  │  ├─ multiplexer_         [std::shared_ptr]
  │  │  ├─ multicast_endpoint_  [std::shared_ptr]
  │  │  ├─ unicast_endpoint_    [std::shared_ptr]
  │  │  ├─ task_queue_          [std::vector<Task>]
  │  │  ├─ timers_              [std::map<id, Timer>]
  │  │  └─ event_module_        [EventModuleClient*]
  │  └─ NOT STARTED YET (no threads running)
  │
  ├─ new ServiceManager("someip_sd_daemon", argv[1], &router)
  │  │  Loads: config JSON → Configuration object
  │  │  Members:
  │  │  ├─ configuration_       [Internal structure]
  │  │  ├─ service_registry_    [Service state]
  │  │  ├─ peer_state_          [Peer connectivity]
  │  │  └─ service_router_      [SdOnlyRouter*]
  │  └─ NOT STARTED YET
  │
  ├─ router.SetServiceManager(&service_manager)
  │  └─ Router now knows about ServiceManager
  │
  ├─ new SdFacade(service_manager, router)
  │  │  Members:
  │  │  ├─ service_manager_     [ServiceManager&]
  │  │  ├─ router_              [SdOnlyRouter&]
  │  │  ├─ server_              [IServer* for message_passing]
  │  │  ├─ connections_         [map<client_id, IServerConnection*>]
  │  │  ├─ clients_             [map<client_id, ClientState>]
  │  │  └─ next_client_id_      [atomic<u16>]
  │  └─ Message_passing server registered (listening)
  │
  ├─ service_manager.init()
  │  └─ Setup configuration objects from JSON
  │
  ├─ service_manager.start()
  │  └─ [Multiplexer thread starts, state machine begins]
  │
  ├─ facade.Start()
  │  └─ [Message_passing listener ready for clients]
  │
  ├─ [Daemon running]
  │  └─ All work serialized on multiplexer thread
  │
  ├─ [Signal received: SIGINT or SIGTERM]
  │  └─ sigwait() returns
  │
  ├─ facade.Stop()
  │  └─ [Closes message_passing listener]
  │
  ├─ service_manager.stop()
  │  └─ [Stops multiplexer thread]
  │
  └─ [All objects destroyed]
     └─ Destructors call in reverse order
        ├─ ~SdFacade()
        ├─ ~ServiceManager()
        ├─ ~SdOnlyRouter()
        │  └─ Closes UDP sockets, eventfd, pipes
        │  └─ Joins multiplexer thread
        │  └─ Stops timers
        └─ ~EventModuleClient()
           └─ Closes message_passing connection
```

---

## 3. Data Flow: Service Discovery Request

```
Client Machine                    Daemon Machine
        │                                │
        │  score::message_passing        │
        │  SendWaitReply(Register)       │
        ├───────────────────────────────►│
        │                                │ SdFacade::HandleClientMessage()
        │                                │ ├─ Allocate client_id = 0x0101
        │                                │ ├─ Post(task to multiplexer)
        │                                │ └─ return
        │                                │
        │◄─────── Notify(Register reply)─┤ SdFacade::Notify()
        │  client_id=0x0101              │ [via message_passing]
        │                                │
        │  score::message_passing        │
        │  SendWaitReply(RequestService  │
        │    0x1234/0x5678)              │
        ├───────────────────────────────►│
        │                                │ SdFacade::HandleClientMessage()
        │                                │ ├─ Encode to internal FindService
        │                                │ ├─ Post(lambda) {
        │                                │ │    ServiceMgr.on_internal_message()
        │                                │ │  }
        │                                │ └─ return
        │                                │
        │◄────── return (no content)─────┤ [Synchronous reply sent back]
        │                                │
        │  [Client may now wait for]     │ [On multiplexer thread:]
        │  [async notification]          │ ServiceManager processes FindService
        │                                │ ├─ [Checks local cache]
        │                                │ ├─ [May send FindService to network]
        │                                │ └─ [Waits for responses]
        │                                │
        │  [Network response arrives]    │
        │                                │ SdOnlyRouter::on_message()
        │                                │ ├─ Receives OfferService on UDP
        │                                │ ├─ ServiceMgr.on_external_message()
        │                                │ │  ├─ [Updates service registry]
        │                                │ │  └─ add_route() callback
        │                                │ │     └─ SdOnlyRouter.add_route()
        │                                │ │        └─ EventModuleClient.Send()
        │                                │ │           [routing command]
        │                                │ └─ send_internal_message() callback
        │                                │    └─ SdFacade.HandleServiceManagerMessage()
        │                                │       └─ Notify all waiting clients
        │                                │
        │◄─ Notify(Availability,        │ SdFacade::Notify()
        │    service=0x1234,            │ [via message_passing Notify]
        │    instance=0x5678,           │
        │    flag=AVAILABLE)            │
        │                                │
        │  [Client processes            │
        │   availability]               │
        │                                │
        └────────────────────────────────┘
```

---

## 4. ServiceManager Callback Flow

```
ServiceManager::on_internal_message(FindService_bytes)
│
├─ [Process by SD state machine]
│
├─→ add_route(0x1234, 0x5678, app_id=0, remote_addr, ...)
│   │ [Synchronous callback from ServiceManager on multiplexer thread]
│   │
│   └─→ SdOnlyRouter::add_route() [runs immediately]
│       │
│       ├─ Check: app_id == 0? [remote service]
│       ├─ ServiceMgr.get_configuration()
│       ├─ Lookup events for 0x1234/0x5678
│       └─ EventModuleClient.Send(AddRoute{...})
│          └─ [Message goes to event module via message_passing]
│
├─→ send_internal_message(OfferService_reply_bytes, client_id=0x0101)
│   │ [Synchronous callback from ServiceManager on multiplexer thread]
│   │
│   └─→ InternalMessageHandler()
│       └─ SdFacade::HandleServiceManagerMessage(0x0101, OfferService_bytes)
│           └─ Notify(0x0101, Availability)
│              └─ message_passing.Send(Notify message to 0x0101)
│
└─ return
```

---

## 5. Threading Model

```
Time ──────────────────────────────────────────────────────► 

Main/startup thread          Multiplexer thread         Client threads
│                            │                          │
│ ctor ServiceManager ──────►│ [not running yet]        │
│ init()                     │ [not running yet]        │
│ start() ──────────────────►│ [START] ◄────────────────┤
│                            │                          │
│ ctor SdFacade             │ [waiting on epoll]       │
│ facade.Start()             │ [waiting on epoll]       │
│                            │                          │
│ sigwait() ◄────────────────┤ [waiting on epoll]       │ client.send(msg)
│ [BLOCKED]                  │                          │ [message_passing]
│                            │                          │ ├─ queued in IServer
│                            │                          │ ├─ event: epoll
│                            │                          │ └─ return
│                            │◄─────────────────────────┤
│                            │ MessageReceivedCallback()│
│                            │ HandleClientMessage()    │
│                            │ ├─ decode message        │
│                            │ ├─ Post(lambda)          │
│                            │ └─ return                │
│                            │                          │ [waits]
│                            │ RunPostedTasks()         │
│                            │ ├─ ServiceMgr. calls     │
│                            │ ├─ add_route() callback  │
│                            │ ├─ send_internal_message │
│                            │ └─ Notify() [async]      │
│                            │                          │
│                            │ epoll again              │ [receives Notify]
│                            │                          │
│ [SIGINT arrives]           │                          │
│ sigwait() ──────► returns  │                          │
│                            │                          │
│ facade.Stop()              │                          │
│ service_manager.stop() ───►│ [EXIT] epoll stops      │
│                            │                          │
│ return                     │ [thread joins]           │
│                            │                          │

Each row represents a time slice. Work flows from client threads
→ multiplexer thread via Post() and event-triggered callbacks.
Everything serializes on the multiplexer thread.
```

---

## 6. Configuration Usage

```
JSON File
{
  "device": {
    "name": "eth0",
    "ipv4": "10.0.3.1",
    "multicast": "224.244.224.245",
    "sd_port": 30491
  },
  "services": [
    {
      "service_id": "0x1234",
      "instances": [{
        "instance_id": "0x5678",
        "events": [
          {"event_id": "0x8778", "type": "field"}
        ]
      }]
    },
    {
      "service_id": "0x2345",
      "instances": [{
        "instance_id": "0x0001",
        "events": [
          {"event_id": "0x8001", "type": "field"}
        ]
      }]
    }
  ]
}
   │
   ▼
main() passes argv[1]
   │
   ▼
ServiceManager constructor
   ├─ lgsomeip::Configuration config = parse_json(argv[1])
   │
   └─ service_manager.configuration_ = config
      └─ Stored internally, used by state machine
         
During add_route(service_id, instance_id, app_id, ...):
   │
   └─ SdOnlyRouter::add_route()
      │
      ├─ auto config = service_manager_.get_configuration()
      │
      ├─ auto service = config.get_services()[service_id]
      │
      ├─ auto instance = service.get_instances()[instance_id]
      │
      ├─ auto events = instance.get_events()
      │  │  [extracts event_id, type, etc.]
      │  └─ For each event: build_event_msg(event_id, type)
      │
      └─ build AddRoute message with events[]
         └─ EventModuleClient.Send()
            └─ event module receives AddRoute with event list
```

---

## 7. State Machine Entry Points

```
┌──────────────────────────────────────────────────────────┐
│          ServiceManager (lg-someip)                      │
│          [SOME/IP-SD State Machine]                      │
└────────────────────┬─────────────────────────────────────┘
                     │
      ┌──────────────┼──────────────┬────────────────────┐
      │              │              │                    │
      ▼              ▼              ▼                    ▼
  on_internal_   on_external_   on_disconnect_   get_config()
  _message()     _message()     _application()   
  [From local    [From network  [Client left]   [Query service
   clients]       SD packets]                     definitions]
      │              │              │                    │
      │              │              │                    │
      ├──────────────┼──────────────┼────────────────────┤
      │              │              │                    │
      ▼              ▼              ▼                    ▼
   [Internal     [External       [Cleanup       [SdOnlyRouter
    SD msg       SD msg          timers &       queries for
    processing]  processing]     subscriptions] event details
                                                in add_route]
      │              │              │                    
      ├──────────────┼──────────────┤                    
      │              │              │                    
      └──────────────┼──────────────┘                    
                     │
         ┌───────────┴───────────┬───────────────┐
         │                       │               │
         ▼                       ▼               ▼
    send_internal_message()  add_route()   send_external_sd_message()
    [Notify local clients]   [Forward to   [Send reply to network]
                              event module]
         │                       │               │
         └───────────┬───────────┴───────────────┘
                     │
                     └─► SdOnlyRouter::* (callbacks)
                         ├─ add_route()
                         ├─ remove_route()
                         ├─ add_subscribe_route()
                         ├─ remove_subscribe_route()
                         ├─ send_internal_message()
                         └─ send_external_sd_message()
```

---

## 8. Message Protocol (Client ↔ Daemon)

```
Opcode.Register (0x01)
   Client ──────────────────────────────► Daemon
   "Give me a client ID"
                                          ├─ Allocate ID (e.g., 0x0101)
                                          └─► Client
   "Here's your ID: 0x0101"
   ◄─────────────────────────────────────

Opcode.RequestService (0x02)
   Client ──────────────────────────────► Daemon
   "Find service 0x1234/0x5678"
                                          ├─ Post to multiplexer
                                          ├─ ServiceMgr.on_internal_message()
                                          │  └─ [Processes, waits for responses]
                                          │
   [Client may wait]                      └─ [Network response arrives]
                                             send_internal_message()
                                             └─► Daemon notifies via Notify()
   ◄─────────────────────────────────────
   "Service 0x1234/0x5678 is AVAILABLE"

Opcode.Subscribe (0x04)
   Client ──────────────────────────────► Daemon
   "Subscribe to 0x1234/0x5678 eventgroup 0x01"
                                          ├─ Post to multiplexer
                                          ├─ ServiceMgr.on_internal_message()
                                          │  └─ add_subscribe_route() callback
                                          │     └─ EventModuleClient.Send()
                                          │        (AddSubscription)
                                          │
   [Client may wait]                      └─ send_internal_message()
                                             └─► Daemon notifies
   ◄─────────────────────────────────────
   "Subscription ACKNOWLEDGED"
```

---

## 9. Component Interactions Matrix

```
                  │ Config │ ServiceMgr │ SdOnlyRouter │ SdFacade │ EventMod
─────────────────┼────────┼────────────┼──────────────┼──────────┼─────────
Configuration    │  ---   │   reads    │    queries   │    no    │   no
                 │        │  (ctor)    │  (callbacks) │          │
─────────────────┼────────┼────────────┼──────────────┼──────────┼─────────
ServiceManager   │   ←    │    ---     │   calls      │  calls   │   no
                 │  (ctor)│            │  callbacks   │  Post()  │
─────────────────┼────────┼────────────┼──────────────┼──────────┼─────────
SdOnlyRouter     │  query │   calls    │    ---       │  callback│  sends
                 │        │   back     │              │          │  commands
─────────────────┼────────┼────────────┼──────────────┼──────────┼─────────
SdFacade         │   no   │   calls    │  calls Post()│    ---   │  no
                 │        │  Post()    │  callback    │          │
─────────────────┼────────┼────────────┼──────────────┼──────────┼─────────
EventModule      │   no   │    no      │  receives    │   no     │   ---
                 │        │            │  commands    │          │
─────────────────┴────────┴────────────┴──────────────┴──────────┴─────────

Legend: "---" = same component, "→" = one-way call/communication,
        "←" = called by, "query" = read-only
```

---

## 10. Deployment: Processes and IPC

```
Physical Machine
│
├─ Process 1: someip_sd_daemon
│  │
│  ├─ Thread: Multiplexer (SdOnlyRouter)
│  │  ├─ Owns: UDP 30491 (SD), epoll
│  │  └─ Runs: ServiceManager callbacks, Post()ed tasks
│  │
│  └─ Listens: score::message_passing server
│     ├─ Clients connect here (Unix socket or IPC)
│     └─ Notify() sends async messages back
│
├─ Process 2: someip_event_module
│  │
│  ├─ Listens: score::message_passing server
│  │  └─ Receives: AddRoute, AddSubscription, ...
│  │
│  ├─ Owns: LoLa GenericSkeleton per service
│  │  ├─ someip/0x1234/0x5678
│  │  │  ├─ event_0x8778
│  │  │  └─ [publishes event samples]
│  │  │
│  │  └─ someip/0x2345/0x0001
│  │     ├─ event_0x8001
│  │     └─ [publishes event samples]
│  │
│  └─ Owns: UDP 30600 (RX notifications from remote)
│     └─ Owns: UDP 30620 (TX notifications to remote)
│
├─ Process 3: test_provider
│  │
│  ├─ Connects: to daemon via score::message_passing
│  │  └─ OfferService(0x2345/0x0001)
│  │
│  └─ Publishes: events to event_module via LoLa
│     ├─ Writes to someip/0x2345/0x0001/event_0x8001
│     └─ Event module sends notifications
│
├─ Process 4: test_client
│  │
│  ├─ Connects: to daemon via score::message_passing
│  │  ├─ RequestService(0x1234/0x5678)
│  │  └─ Subscribe(0x1234/0x5678, eventgroup 0x01)
│  │
│  └─ Receives: events from event_module via LoLa
│     └─ Reads from someip/0x1234/0x5678/event_0x8778
│
└─ Network: UDP multicast 224.244.224.245:30491 (SD)
   └─ Peers exchange SOME/IP-SD OfferService/FindService/Subscribe
```

---

## Summary: The Three Pillars

```
              CONFIGURATION                SERVICE MANAGER            SD ENDPOINT
              ═══════════════                ════════════════          ═══════════

              Services list                 SOME/IP-SD protocol       UDP multicast
              Event definitions             State machine             Multiplexer
              Network setup                 Routing decisions         Task queue
              Loaded from JSON              Callbacks to router       Timers (QNX)

                        ║                           ║                      ║
                        ║                           ║                      ║
        ┌───────────────╝                           ║                      ║
        │                                           ║                      ║
        └────────────────────────────────────► SdFacade ◄─────────────────┘
                                                    ║
                                                    ║
                                    ┌───────────────┼───────────────┐
                                    │               │               │
                                    ▼               ▼               ▼
                              Clients        EventModuleClient    Network
                           (via message_        (LoLa routes)    (UDP 30491)
                            passing)
```
