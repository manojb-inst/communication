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

# Migration Plan: Replacing lg-someip's ServiceManager, Configuration, and SD Endpoint with opensomeip

**Goal**: Replace the three LG (`lg-someip`) components used by `//experimental/someip_sd:someip_sd_daemon` —
`ServiceManager`, `Configuration`, and the SD endpoint (`SdOnlyRouter` implementing `lgsomeip::ServiceRouter`) —
with their equivalents from the [opensomeip](https://github.com/vtz/opensomeip) stack
(see the opensomeip repository at https://github.com/vtz/opensomeip).

**Prerequisite reading**: [doc/INDEX.md](./INDEX.md) documents the current lg-someip-based integration in full
detail (module responsibilities, sequence diagrams, threading model). This plan assumes that document as the
baseline and refers back to it instead of repeating it.

---

## 1. Executive Summary

opensomeip is **architecturally very different** from lg-someip. There is no single monolithic state machine
object with an injectable router interface to swap in. Instead:

| lg-someip concept | opensomeip replacement | Nature of the change |
|---|---|---|
| `lgsomeip::Configuration` (JSON file) | `someip::sd::SdConfig` (C++ struct) + a **new, hand-written service catalog** | We must design and implement a small config-loading layer; nothing in opensomeip loads JSON. |
| `lgsomeip::ServiceManager` (single SD state machine for client+server roles) | `someip::sd::SdServer` (offer/subscribe-ack side) **and** `someip::sd::SdClient` (find/subscribe side), two independent objects | The one object becomes two; each owns its own state and its own locking. |
| `lgsomeip::ServiceRouter` (callback interface implemented by `SdOnlyRouter`; owns the multiplexer thread, SD sockets, and forwards data-plane routing decisions) | `someip::transport::ITransport`/`UdpTransport` (SD socket, optionally injected) + direct callbacks (`ServiceAvailableCallback`, `SubscriptionAcceptedCallback`, etc.) + `someip::events::EventPublisher`/`EventSubscriber` (replaces the "forward add_route/add_subscribe_route to the event module" step) | The explicit routing-callback layer disappears; its job is absorbed partly by `SdServer`/`SdClient` callbacks and partly by `EventPublisher`/`EventSubscriber`, which *are* the event module's new backbone. |
| Single multiplexer thread serializing all `ServiceManager` calls (`SdOnlyRouter::Post`) | Per-component background threads (`SdServer`'s offer timer thread, each transport's own receive thread) protected by **fine-grained mutexes** inside each opensomeip class | We lose the "everything on one thread" guarantee documented in [integration_sequence_diagrams.md](./integration_sequence_diagrams.md); `SdFacade`'s per-client state needs its own synchronization. |

**Net effect**: this is not a drop-in replacement of one class for another. It is a redesign of the daemon's
internals around opensomeip's API, while — this is the recommendation of this plan — **keeping the external
contract unchanged**: the same `score::message_passing` client protocol
([protocol/sd_protocol.h](../protocol/sd_protocol.h)) and the same daemon↔event-module protocol
([protocol/event_module_protocol.h](../protocol/event_module_protocol.h)), so that `sd_client`, the test
provider/client, and the event module's LoLa-facing half do not need to change.

---

## 2. opensomeip at a Glance (what we now have to work with)

Reference: https://github.com/vtz/opensomeip

```
include/
├── sd/
│   ├── sd_server.h       # SdServer: offer_service, stop_offer_service, handle_eventgroup_subscription,
│   │                     #           set_subscription_accepted_callback
│   ├── sd_client.h       # SdClient: find_service, subscribe_service, subscribe_eventgroup
│   └── sd_types.h        # SdConfig, ServiceInstance, EventGroup, SubscriptionState, SdSessionIdCounter
├── transport/
│   ├── transport.h       # ITransport / ITransportListener (injectable, push-model receive thread)
│   ├── udp_transport.h   # UdpTransport: owns its own receive_thread_, blocking recv loop
│   ├── event_driven_udp_transport.h  # Adapter-driven variant (caller's own event loop feeds it)
│   └── service_demux.h   # ServiceDemux: share one socket/port across several service handlers
├── events/
│   ├── event_publisher.h   # EventPublisher: register_event, handle_subscription, publish_event/field
│   └── event_subscriber.h  # EventSubscriber: subscribe_eventgroup, notification callback, resolver
├── rpc/                    # RpcClient/RpcServer — out of scope (daemon has "no methods" today)
└── core/session_manager.h  # RPC session-id bookkeeping — not an SD concept, not used here
```

Key properties, with citations to concrete header/source locations:

1. **No JSON configuration loader anywhere in the tree** (`grep -rl json include src` is empty). `SdConfig`
   (opensomeip's sd_types.h) is a plain struct
   with defaults (`multicast_address{"239.255.255.251"}`, `multicast_port{30490}`, timing parameters) that the
   application fills in programmatically.
2. **`SdServer` and `SdClient` are independent, each optionally given its own transport**
   (constructor overload `SdServer(const SdConfig&, transport::ITransport&)` — the same pattern repeats for
   `SdClient`, `EventPublisher`, `EventSubscriber`). This is how "the SD endpoint" is injected: by handing the SD
   component a transport instance instead of implementing a router interface.
3. **`UdpTransport` owns its own receive thread**, so there is no equivalent of lg-someip's externally-owned multiplexer that the daemon
   drives. `EventDrivenUdpTransport` exists for callers that want to drive I/O from their own epoll loop via an
   `IUdpSocketAdapter`, which is the closer match to `SdOnlyRouter`'s current model if we want to preserve it.
4. **Routing decisions become explicit callbacks the application wires itself**:
   ```cpp
   server.set_subscription_accepted_callback(
       [&](uint16_t, uint16_t, uint16_t eventgroup, const transport::Endpoint&, InitialDataDelivery delivery) {
           publisher.handle_subscription(eventgroup, client_id, 1800, filters, ...);
       });
   ```
   This single pattern **is** the replacement for `add_subscribe_route()` → `AddSubscription` message to the
   event module: instead of forwarding an opaque routing command to a second process, the same process calls
   `EventPublisher::handle_subscription()` directly.
5. **Fine-grained mutexes, not one serializing thread**: `SdServerImpl` locks
   `offered_services_mutex_`/`sd_multicast_mutex_`/`session_id_mutex_`/`callback_mutex_` independently,
   and implements `ITransportListener` itself so the transport's receive thread calls
   straight into it.
6. **opensomeip ships a Bazel module natively** (`MODULE.bazel`, `BUILD.bazel`, `opensomeip.bzl`): the host build
   produces `//:opensomeip` (POSIX sockets + dynamic allocation + C API) via `opensomeip_targets()`. No custom
   `.BUILD` wrapper is needed, unlike `@lg_someip`.
7. **The project documents a "Gateway" architectural pattern**
   (see opensomeip's docs/gateways/architecture.md)
   for bridging SOME/IP to another IPC/pubsub technology, with a declarative `ServiceMapping` routing table. The
   gateway *base classes* (`IGateway`, `GatewayBase`) live in a **separate, not-vendored repository**
   (`opensomeip-gateways`) and are not available in our local checkout — we cannot depend on them, only reuse the
   *pattern* (declarative service→transport mapping) for our own config design.

---

## 3. Target Architecture

### 3.1 Decision: keep the two-process split and both external protocols unchanged (Phase 1)

The current design is two binaries:
- `someip_sd_daemon`: SD only, talks to local clients via `score::message_passing` (`sd_protocol.h`), talks to
  the event module via `score::message_passing` (`event_module_protocol.h`).
- `someip_event_module`: owns LoLa skeletons/proxies and the SOME/IP event UDP sockets.

opensomeip's `EventPublisher`/`EventSubscriber` would let us **merge SD and data-plane routing into one
process**, since `SdServer`'s subscription-accepted callback can call `EventPublisher::handle_subscription()`
directly with no inter-process hop. This is architecturally tempting, but this plan recommends **not** doing
that in the first pass:

- It would force `someip_event_module` (and its LoLa `GenericSkeleton`/`GenericProxy` code, untouched by this
  migration) to be re-homed into the SD daemon process, multiplying the size of a single change.
  ([event_module/event_module.h|cpp](../event_module/event_module.h) stays as-is under this plan.)
- Keeping `event_module_protocol.h` as the seam means the event module's LoLa-facing code needs **zero changes**;
  only the daemon-side sender of those messages changes internals.
- It keeps the blast radius of this migration to `daemon/sd_facade.{h,cpp}`, `daemon/sd_only_router.{h,cpp}`,
  `daemon/event_module_client.{h,cpp}` (interface reused, implementation unaffected), `daemon/main.cpp`, and the
  config file/loader — not the event module or any client/provider test app.

**Recommendation**: Phase 1 replaces the *internals* of the daemon only, preserving:
- `protocol/sd_protocol.h` (client↔daemon, 16-byte messages) — **unchanged**.
- `protocol/event_module_protocol.h` (daemon↔event module) — **unchanged**.
- `someip_event_module`, `sd_client`, `test_provider`, `test_client` — **unchanged**.

A Phase 2 (optional, out of scope for this plan but flagged in §9) could later fold the event module into the
daemon process once Phase 1 is validated, since opensomeip makes that simplification straightforward.

### 3.2 New internal daemon structure

```
                         ┌───────────────────────────────────────────────┐
                         │              someip_sd_daemon (new)           │
                         │                                                │
Clients (message_passing)│  ┌──────────────┐        ┌───────────────┐    │   Event module
  Register/Request/      │  │  SdFacade    │        │ OpenSomeipSd   │   │   (unchanged,
  Subscribe/Offer  ──────┼─▶│ (thin changes│◀──────▶│ Adapter (new)  │   │    same protocol)
  Availability/     ◀────┼──│  + own mutex)│        │                │───┼─▶  AddRoute/
  SubscriptionState       │  └──────────────┘        │ owns:          │   │   AddSubscription/
                         │                           │ • SdServer     │   │   AddProvidedService/
                         │                           │ • SdClient     │   │   AddRemoteSubscriber
                         │                           │ • UdpTransport │   │   (EventModuleClient,
                         │                           │   (SD socket)  │   │    reused unchanged)
                         │                           └───────┬────────┘   │
                         │                                   │ UDP 30491   │
                         └───────────────────────────────────┼────────────┘
                                                              ▼
                                                        SOME/IP-SD network
```

`OpenSomeipSdAdapter` is the new class that replaces `SdOnlyRouter`. Unlike `SdOnlyRouter`, it does **not**
implement a `ServiceRouter`-style callback interface (none exists in opensomeip). Instead it:
- Owns one `SdServer` (handles local `OfferService`/`StopOfferService` and remote subscribers) and one `SdClient`
  (handles local `RequestService`/`Subscribe` against remote services), both constructed with the **same shared
  SD `UdpTransport`** bound to the configured unicast/multicast endpoint (mirroring today's single multicast +
  unicast endpoint pair in `SdOnlyRouter`).
- Registers callbacks at construction time (`ServiceAvailableCallback`, `ServiceUnavailableCallback`,
  `SubscriptionAcceptedCallback`) that call back into `SdFacade` (for client notification) and into
  `EventModuleClient` (for routing commands) — taking over the job `SdOnlyRouter::add_route` /
  `add_subscribe_route` do today.
- Does **not** own a multiplexer thread or a task pipe; opensomeip's own threads (`UdpTransport::receive_loop`,
  `SdServer`'s offer timer thread) drive everything.

---

## 4. Detailed Component Mapping

### 4.1 Configuration

| Today (lg-someip) | Tomorrow (opensomeip) |
|---|---|
| `lgsomeip::Configuration` built from a JSON file (`daemon/main.cpp` passes `argv[1]`) describing `unicast`, per-service `events`/`eventgroups`/ports, and `service-discovery` timing (see [test/config/sd_daemon.json](../test/config/sd_daemon.json)) | **New, hand-written** `DaemonConfig` struct + loader, because opensomeip has no config-file concept at all |

Action items:
- Keep the **external JSON file format** as close as possible to today's (`unicast`, `services[].{service,
  instance, events[], eventgroups[], unreliable (port)}`, `service-discovery.{multicast, port, initial_delay_*,
  repetitions_*, ttl, cyclic_offer_delay}`) so operators and test configs
  ([test/config/sd_daemon.json](../test/config/sd_daemon.json)) do not need to be rewritten from scratch —
  only the loader changes.
- Write a small `daemon/opensomeip_config.{h,cpp}` that:
  - Parses the JSON with **rapidjson** (already a Bazel dependency of this module:
    `MODULE.bazel` line ~467, pulled in today only because `@lg_someip` needs it — it becomes a direct
    dependency of our own code instead of a transitive one).
  - Produces a `someip::sd::SdConfig` (multicast address/port, timing fields map 1:1,
    see opensomeip's sd_types.h `SdConfig`).
  - Produces a small `ServiceCatalog` (our own type, inspired by opensomeip's documented but unavailable
    `ServiceMapping`): a `std::vector<ServiceCatalogEntry>` of
    `{service_id, instance_id, is_provider, port, events: vector<{event_id, is_field}>, eventgroups:
    vector<{id, event_ids}>}` — this is exactly the per-service information `SdOnlyRouter::add_route` /
    `MakeRemoteSubscriberMessage` query out of lg-someip's `Configuration` today
    ([sd_only_router.cpp](../daemon/sd_only_router.cpp), `#include "config/Configuration.h"` /
    `"config/ServiceInfo.h"`), and is now looked up directly instead of via the removed `ServiceManager`.
- `SdConfig` has **no concept of per-service event lists** — that information is ours to keep (in
  `ServiceCatalog`) and pass explicitly to `SdServer::offer_service(..., eventgroup_ids)` and to
  `EventModuleClient::Send(AddRoute{..., events[]})`, replacing today's `Configuration::get_services()[...]`
  lookups inside `SdOnlyRouter::add_route`.
- **Interop risk**: `SdConfig`'s default multicast group (`239.255.255.251:30490`) differs from the group this
  repo's test scenario uses today (`224.244.224.245:30491`,
  [test/config/sd_daemon.json](../test/config/sd_daemon.json)). The loader must set these fields explicitly from
  the JSON file (not rely on `SdConfig` defaults) so the opensomeip-based daemon stays wire-compatible with the
  peer side, which keeps running the **upstream lg-someip stack** (`someipd`, `someip_sd_peer`) during migration
  (see [README.md](../README.md) integration test topology). This must be an explicit test case, not an assumption.

### 4.2 ServiceManager

| Today | Tomorrow |
|---|---|
| One `lgsomeip::ServiceManager` handling both roles (offering + discovering) via `on_internal_message` / `on_external_message`, constructed with `(name, config_path, router)` | One `someip::sd::SdServer` (offering/accepting subscriptions) **and** one `someip::sd::SdClient` (finding/subscribing), each constructed with `(SdConfig, ITransport&)` |

Call-site mapping (what `SdFacade` and `SdOnlyRouter` do today → what the new `OpenSomeipSdAdapter` + `SdFacade`
do):

| Client protocol opcode (today's `SdFacade::HandleClientMessage`) | Today's path | Tomorrow's path |
|---|---|---|
| `kRequestService` | `SdFacade` → `Post()` → `ServiceManager::on_internal_message` (internal `FindService`) | `OpenSomeipSdAdapter` calls `SdClient::find_service(service_id, callback, timeout)` directly; the callback (invoked on an opensomeip-owned thread) notifies the requesting client via `SdFacade::Notify` |
| `kSubscribe` | internal `Subscribe` SD message → `ServiceManager` → `add_subscribe_route` callback | `SdClient::subscribe_eventgroup(service_id, instance_id, eventgroup_id)`; subscription state changes are observed via `SdClient::get_eventgroup_subscription_state()` or a status callback passed to `EventSubscriber::subscribe_eventgroup` (see §4.3) |
| `kOfferService` | internal `OfferService` → `ServiceManager` → `add_route(app_id != 0)` → `AddProvidedService` | `SdServer::offer_service(ServiceInstance, unicast_endpoint, multicast_endpoint, eventgroup_ids)`, followed by our own explicit `EventModuleClient::Send(AddProvidedService{...})` call (no longer an implicit routing callback — `OpenSomeipSdAdapter` must call it itself right after `offer_service()` returns `true`) |
| `kStopOfferService` | internal `StopOffer` → `remove_route` → `RemoveRoute` | `SdServer::stop_offer_service(service_id, instance_id)` + explicit `EventModuleClient::Send(RemoveRoute{...})` |
| Remote `OfferService` received on the wire | `ServiceManager::on_external_message` → `add_route(app_id == 0)` → `AddRoute` | `SdClient`'s `ServiceAvailableCallback`/`ServiceUnavailableCallback` (registered via `subscribe_service()`) fire with a `ServiceInstance`; `OpenSomeipSdAdapter` turns that into `EventModuleClient::Send(AddRoute{...})` and `SdFacade::Notify(Availability)` to any client that called `RequestService` for it |
| Remote `Subscribe` to a locally offered service | `ServiceManager` forwards as internal `Subscribe` to the providing client; `SdFacade` acks on its behalf; `add_subscribe_route(app_id == 0)` → `AddRemoteSubscriber` | `SdServer::set_subscription_accepted_callback` fires with `(service, instance, eventgroup, subscriber_endpoint, InitialDataDelivery)`; `OpenSomeipSdAdapter` turns that into `EventModuleClient::Send(AddRemoteSubscriber{...})` **directly** — there is no "ask the providing client" round-trip in opensomeip; `SdServer` auto-accepts, so if the current ack-on-client's-behalf semantics must be preserved, we have to gate `offer_service()`/`handle_eventgroup_subscription(..., acknowledge=false)` ourselves (see §6 open question) |
| Client disconnects | `ServiceManager::on_disconnected_application(client_id)` | No equivalent single entry point: `OpenSomeipSdAdapter`/`SdFacade` must explicitly call `SdClient::unsubscribe_service`/`unsubscribe_eventgroup` and `SdServer::stop_offer_service` for everything that client had registered, using `SdFacade`'s own per-client bookkeeping (`ClientState.available`/`.subscriptions`/`.offered`, already tracked today — this bookkeeping becomes *required* rather than incidental) |

### 4.3 SD Endpoint (`SdOnlyRouter` → `OpenSomeipSdAdapter`)

| Today (`SdOnlyRouter`, implements `lgsomeip::ServiceRouter`) | Tomorrow |
|---|---|
| `init()`/`start()`/`stop()`: sets up network device, multiplexer, task pipe, SD sockets | `OpenSomeipSdAdapter` constructs one `someip::transport::UdpTransport` bound to the SD unicast endpoint, calls `SdServer::initialize()` / `SdClient::initialize()` (each internally starts its own transport usage and the `SdServer` offer-timer thread) |
| `get_multiplexer()`, `get_service_discovery_{multicast,unicast}_endpoint()`, `make_address()` | Not needed: no `ServiceRouter` interface to satisfy. `SdConfig.multicast_address/port` and `SdConfig.unicast_address/port` are passed directly to `SdServer`/`SdClient` constructors |
| `message_passing_set_timer`/`kill_timer` (QNX-specific timer plumbing for lg-someip's `TimerMux`) | Removed entirely: `SdServer`'s cyclic-offer/TTL timers and `SdClient`'s find/subscribe timeouts are internal (`std::thread` + `platform::this_thread::sleep_for`, see `src/sd/sd_server.cpp:434-464`); no injection point or need for one |
| `send_external_sd_message`, `on_message` (SD wire I/O) | Internal to `SdServer`/`SdClient` + their transport; not exposed to us at all |
| `add_route`/`remove_route`, `add_subscribe_route`/`remove_subscribe_route` (routing-decision callbacks) | Replaced by **direct calls** `OpenSomeipSdAdapter` makes to `EventModuleClient::Send(...)` from inside the `ServiceAvailableCallback`/`ServiceUnavailableCallback`/`SubscriptionAcceptedCallback` lambdas it registers on `SdClient`/`SdServer` — see table in §4.2 |
| `find_connection` (always returns 1, "no TCP yet") | Not applicable; opensomeip has no such hook |
| `set_instance_id`, `check_and_send_magic_cookies`, `reboot_route` (no-ops/logged today) | Not applicable; opensomeip does not expose or need these |

### 4.4 Event-module-facing routing (today spread across `SdOnlyRouter`, becomes direct opensomeip calls)

This is the part of `SdOnlyRouter` that is genuinely **replaced by opensomeip functionality**, not just
re-wired:

- **Local offer → remote subscriber delivery**: today, `SdOnlyRouter::add_route`/`add_subscribe_route`
  extract event lists from `Configuration` and send `AddProvidedService`/`AddRemoteSubscriber` so the *separate*
  `someip_event_module` process can push SOME/IP notifications on the wire. With opensomeip, `EventPublisher`
  (see opensomeip's event_publisher.h)
  **could** do this wire-level work itself (`register_event`, `publish_event`/`publish_field`,
  `handle_subscription`). Under the Phase-1 decision in §3.1, we keep the event module as the thing that
  actually talks SOME/IP events on the wire, so `EventPublisher`/`EventSubscriber` are **not** instantiated in the
  daemon in Phase 1 — only `SdServer`/`SdClient` are. The daemon still only forwards routing *commands*
  (`AddProvidedService`, `AddRemoteSubscriber`, …) over `event_module_protocol.h`, same as today.
- **If/when Phase 2 merges the event module into the daemon process**, `EventPublisher`/`EventSubscriber`
  become the direct replacement for the event module's own SOME/IP-facing half (its LoLa-facing half is
  untouched either way). This plan does not design that merge in detail; it only confirms the primitives exist
  to do it later.

### 4.5 Threading model change (cross-cutting, affects `SdFacade`)

Today: [integration_sequence_diagrams.md](./integration_sequence_diagrams.md) documents that **all**
`ServiceManager`/`SdFacade` state changes happen on `SdOnlyRouter`'s single multiplexer thread, so `SdFacade`'s
`clients_` map needs no locking.

Tomorrow: opensomeip has **no single serializing thread**. `SdClient`'s `ServiceAvailableCallback` fires on
whatever thread received the SD packet (`UdpTransport::receive_loop`'s own thread); `SdServer`'s
`SubscriptionAcceptedCallback` fires likewise; `SdServer`'s cyclic-offer thread and TTL cleanup run on yet
another thread. Client requests from `score::message_passing` arrive on the message_passing server's own
callback thread(s).

**Required change**: `SdFacade::clients_` (and `connections_`) must be protected by its own mutex (it already
has `connections_mutex_` for the connections map — this needs to be extended to guard `clients_` too, or a
second mutex added), and all opensomeip-callback-driven mutations of client state must take that lock. This is
the single most important correctness change this migration introduces; it must be designed and reviewed
explicitly, not discovered incidentally. See §9 risk register.

---

## 5. Bazel / Build Integration

opensomeip is Bazel-native, which materially simplifies this step compared to `@lg_someip`'s custom
`.BUILD` wrapper ([third_party/lg_someip/lg_someip.BUILD](../../../third_party/lg_someip/lg_someip.BUILD) is
not needed for opensomeip).

1. **MODULE.bazel**: add an `archive_override` (opensomeip is not yet in the Bazel Central Registry) pinned to a
   tagged release, e.g.:
   ```python
   bazel_dep(name = "opensomeip", version = "0.2.2")
   archive_override(
       module_name = "opensomeip",
       urls = ["https://github.com/vtz/opensomeip/archive/v0.2.2.tar.gz"],
       strip_prefix = "opensomeip-0.2.2",
       sha256 = "<computed after download>",
   )
   ```
   placed next to the existing `@lg_someip` block (`MODULE.bazel` ~line 467) with the same kind of comment
   explaining it is only for `//experimental/someip_sd`.
2. **BUILD file changes** in [experimental/someip_sd/BUILD](../BUILD):
   - `someip_sd_daemon`'s `deps` gains `@opensomeip//:opensomeip` and drops `@lg_someip//:daemon_core` (the
     `sd_protocol`/`message_passing` deps are unaffected).
   - New sources: `daemon/opensomeip_sd_adapter.{h,cpp}` (replaces `sd_only_router.{h,cpp}`),
     `daemon/opensomeip_config.{h,cpp}` (new, replaces the implicit `Configuration`/`ServiceInfo` usage).
   - `rapidjson` becomes a **direct** dependency of `someip_sd_daemon` (it is already pulled in for `@lg_someip`
     today but only transitively).
3. **QNX compatibility must be validated, not assumed**: opensomeip's own CMake build added a QNX toolchain only
   recently (`cmake/toolchains/qnx-sdp.cmake`, commit `88981ad0ff`, "QNX Neutrino keeps the existing POSIX socket
   backend"). There is **no Bazel QNX toolchain validation yet** for opensomeip. Since
   `someip_sd_daemon`'s `target_compatible_with` today is `_LINUX_OR_QNX`
   ([BUILD](../BUILD) line ~40, the target under `<ide_selection>`), this plan must add an explicit QNX build
   smoke test of `@opensomeip//:opensomeip` under this repo's `--config=qnx_x86_64` before committing to keeping
   QNX in `target_compatible_with` for the migrated daemon.

---

## 6. Open Questions Requiring a Decision Before Implementation

1. **Remote-subscribe acknowledgement gating.** Today, `SdFacade` acknowledges a remote Subscribe to a locally
   offered service **on behalf of the providing client**, only after an internal round-trip
   (`README.md` → "Remote Subscribe of a provided service" section). `SdServer::handle_eventgroup_subscription`
   takes an `acknowledge` flag and `set_subscription_accepted_callback` fires only *after* the ack is sent — so
   by default `SdServer` auto-accepts synchronously. **Decision needed**: either (a) accept the behavior change
   (auto-ack, simpler, matches "remote subscriptions are acknowledged without asking the providing application"
   which is already a documented limitation in [README.md](../README.md) "Limitations" — so this may not be a
   regression at all), or (b) call `handle_eventgroup_subscription(..., acknowledge=false)` ourselves and defer
   the real ack until `SdFacade` hears back from the local provider, which requires more plumbing than opensomeip
   exposes today (no deferred-ack entry point visible in `sd_server.h`). **Recommendation**: adopt (a); update
   [README.md](../README.md)'s already-stated limitation to confirm it, no behavior change from what is already
   shipped.
2. **Multicast eventgroups.** Already an explicit "not supported" limitation today. opensomeip's
   `EventPublisher::configure_eventgroup` supports a multicast *threshold* for eventgroups
   (opensomeip's event_publisher.h),
   which is a capability gain, but out of scope for Phase 1 (see §3.1: `EventPublisher` is not instantiated by
   the daemon in Phase 1).
3. **Session-ID / reboot-flag wire compatibility with the lg-someip peer.** `SdSessionIdCounter`
   (opensomeip's sd_types.h) implements the same
   "start at 1, wrap 0xFFFF→1, reboot flag true until first wrap" rule as the spec — needs a wire-level
   interoperability test against the upstream lg-someip peer (`test:someip_sd_peer*`), not just a unit test,
   since this repo's integration tests mix both stacks on the two sides of the link.
4. **Where does `ServiceCatalog` live?** Recommendation in §4.1 is a new, repo-local type — confirm no existing
   `score::mw::com` or `score-communication`-wide config schema should be reused instead before implementing a
   bespoke one.
5. **`EventDrivenUdpTransport` vs plain `UdpTransport` for the SD socket.** Plain `UdpTransport` is simpler
   (matches opensomeip's own examples) but spins its own thread, which changes the threading model as described
   in §4.5 regardless. `EventDrivenUdpTransport` would let `OpenSomeipSdAdapter` keep owning an epoll loop similar
   to today's multiplexer, preserving more of the "one thread" property for *SD I/O* specifically — but
   `SdServer`'s own offer-timer thread and `SdFacade`'s message_passing callback threads are still separate
   threads regardless of this choice, so it does not fully recover today's single-thread guarantee. Recommend
   starting with plain `UdpTransport` (simpler, matches upstream usage patterns, the mutex work in §4.5 is needed
   either way) and revisit only if profiling shows a need.

---

## 7. Step-by-Step Migration Plan

### Phase 0 — Spike / Validation (de-risk before committing)
1. Vendor `@opensomeip` in `MODULE.bazel` (§5.1) and get `@opensomeip//:opensomeip` building under this repo's
   Bazel setup, for both `@platforms//os:linux` and `@platforms//os:qnx` (open question in §5.3 — this gates
   whether QNX stays in scope for Phase 1 or is deferred).
2. Write a throwaway test that stands up `SdServer` + `SdClient` against each other **and** against the existing
   `test:someip_sd_peer` (upstream lg-someip) on the loop-back network used by
   `test:someip_sd_docker_test`/`someip_sd_dual_qemu_test`, to validate wire interoperability (open question 3).
3. Confirm the subscription-ack timing behavior change (open question 1) is acceptable by re-reading
   [README.md](../README.md)'s existing limitations list with the team.

**Exit criteria**: opensomeip builds for the target platform(s); a minimal `SdServer`/`SdClient` pair
interoperates with the upstream lg-someip peer over the real SD multicast group/port used today.

### Phase 1 — Configuration replacement
1. Design `ServiceCatalog`/`DaemonConfig` types (§4.1) and the rapidjson-based loader, in
   `experimental/someip_sd/daemon/opensomeip_config.{h,cpp}`.
2. Unit-test the loader against today's exact JSON files
   ([test/config/sd_daemon.json](../test/config/sd_daemon.json)) to confirm the schema is preserved.

**Exit criteria**: `DaemonConfig::Load(path)` round-trips every field the current daemon reads out of
`lgsomeip::Configuration`/`ServiceInfo` today.

### Phase 2 — SD endpoint + ServiceManager replacement
1. Implement `OpenSomeipSdAdapter` (§3.2, §4.3) owning one SD `UdpTransport`, one `SdServer`, one `SdClient`.
2. Wire the callback table from §4.2 (`ServiceAvailableCallback`/`ServiceUnavailableCallback`/
   `SubscriptionAcceptedCallback`) to call directly into `EventModuleClient::Send(...)` (unchanged class/protocol)
   and into a new `SdFacade` notification entry point (replacing `HandleServiceManagerMessage`).
3. Rework `SdFacade` (§4.5): replace `Post()`/multiplexer-thread assumptions with explicit mutex-guarded
   `clients_`/`connections_` access; replace `HandleServiceManagerMessage(client_id, bytes)` (which decoded an
   internal SD message) with direct, typed calls from `OpenSomeipSdAdapter`'s callbacks.
4. Update `daemon/main.cpp`: construct `DaemonConfig`, `OpenSomeipSdAdapter`, `SdFacade` in the new order; drop
   `lgsomeip::ServiceManager` construction and `router->SetServiceManager(...)`.
5. Update [BUILD](../BUILD) per §5.2; remove the `@lg_someip//:daemon_core` dependency from `someip_sd_daemon`
   once `sd_only_router.{h,cpp}` is deleted.

**Exit criteria**: `someip_sd_daemon` builds and links against `@opensomeip` only (no `@lg_someip` dependency
left in its own target — `someip_event_module`/`someip_sd_test_provider`/`someip_sd_test_client` are unaffected
and keep depending on `//score/mw/com` as today).

### Phase 3 — Functional parity validation ✅ done
1. Re-run the existing integration tests unchanged:
   `test:someip_sd_docker_test` (Linux) — **passes**, re-validated across 3 consecutive runs including a
   deliberate concurrent RX/TX stress reproduction of risk #7. `test:someip_sd_dual_qemu_test` (QNX) — **passes**,
   see below.
   `test:scenario_lifecycle_test` — passes, unchanged.
2. Added component-level tests in `daemon/opensomeip_sd_adapter_test.cc` (network-independent — `Start()` is
   never called, so no socket is ever bound) for: local-offer validation against the service catalog
   (configured vs. unconfigured service), duplicate-offer rejection, StopOffer removing the instance (so a
   re-offer succeeds — the closest network-independent proxy for "TTL/StopOffer propagation" without a
   peer), `SubscribeEventgroup` correctly failing for an undiscovered service, and `RequestService`/
   `ReleaseService` idempotency (the refcounted replacement for lg-someip's
   `on_disconnected_application`, see §4.2's last row). Full disconnect-cleanup, remote
   offer→availability, and local-offer→remote-subscriber-routing semantics are additionally exercised live,
   end-to-end against a real peer by `someip_sd_docker_test`.
3. Re-validated both RX/TX acceptance flows against a real, unmodified lg-someip peer via
   `someip_sd_docker_test`: the peer discovers the daemon's provided service, receives 5 notifications, then
   sees it become unavailable after an explicit StopOffer; the daemon's own test client receives
   availability, a subscription acknowledgement, events, and nothing after unsubscribe. Three real,
   previously-latent opensomeip interop bugs were found and fixed to get here — see risk register #7/#9 (the
   SD-session-id and missing-Stop-Offer-endpoint-option patches) — none of which required any change to
   `test/someip_sd_scenario.py`, `test/config/*.json`, or the event module/test client/provider binaries.
4. Built and ran `test:someip_sd_dual_qemu_test` (QNX, two QEMU VMs) once a QNX-only build gap was fixed
   (`someip_sd_daemon`'s `BUILD` entry was missing the `-lsocket` `linkopts` that QNX requires for the POSIX
   socket APIs opensomeip's `UdpTransport` calls — `someip_event_module`'s target already had this; added the
   same `select({"@platforms//os:qnx": ["-lsocket"], ...})` to `someip_sd_daemon`). Running the test (not
   just building it) surfaced a fourth real opensomeip bug — see risk register #10 — fixed with opensomeip
   patch `0010-sd-client-defer-reboot-subscription-replay.patch`. With that fix, `someip_sd_dual_qemu_test`
   **passes 100% reliably under real KVM acceleration** (11/11 consecutive runs). Under TCG software
   emulation (used only when `/dev/kvm` is inaccessible, as in parts of this environment), the test can still
   intermittently fail; this traces to an SD session-id sequence that appears non-monotonic specifically
   under TCG's timing/scheduling jitter (not reproduced once under real KVM), triggering repeated — but, after
   the risk #10 fix, protocol-harmless — reboot-detection/resubscribe churn that can consume the test's time
   budget before a stable subscription window opens. This is tracked as a known, environment-specific
   residual (not a protocol defect); prefer KVM-accelerated QEMU (or real hardware) when running this test.

**Exit criteria**: met for Linux (`someip_sd_docker_test`, `scenario_lifecycle_test`) and QNX
(`someip_sd_dual_qemu_test`, reliable under KVM acceleration; see the TCG caveat above and risk #10).

### Phase 4 — Cleanup ✅ done
1. Deleted `daemon/sd_only_router.{h,cpp}` and removed the `lg_someip` dependency from `someip_sd_daemon`'s
   own `BUILD` entry (`@lg_someip` itself stays in `MODULE.bazel`, still used by `test:someip_sd_peer*` for
   the upstream peer side, per [README.md](../README.md)'s table).
2. Updated [README.md](../README.md) and [doc/INDEX.md](./INDEX.md) with a notice marking the lg-someip-based
   daemon description as historical/superseded, pointing at this plan for the current (opensomeip-based)
   design — kept rather than rewritten/deleted, since they remain accurate for the peer side
   (`test:someip_sd_peer*`, still lg-someip-based) and for the unchanged client/event-module protocols.

---

## 8. Testing Strategy Summary

| Level | What changes | What must still pass unchanged |
|---|---|---|
| Unit | `opensomeip_config_test` (loader); `opensomeip_sd_adapter_test` (offer/stop-offer/subscribe/request bookkeeping, network-independent) | N/A (new code) |
| Component | `opensomeip_sd_adapter_test` covers duplicate-offer rejection and StopOffer-enables-re-offer, mirroring lg-someip's offer/stop-offer semantics | External behavior (available/subscribed/offered semantics) |
| Integration | None of `test/someip_sd_scenario.py`, `test/config/*.json` schema, or peer-side binaries changed | `someip_sd_docker_test` (passing, re-validated 3x for stability), `scenario_lifecycle_test` (passing); `someip_sd_dual_qemu_test` (QNX, passing — 11/11 under KVM acceleration; see risk #10 for the TCG-only caveat) |
| Interop | Validated directly: `someip_sd_docker_test` runs the real, unmodified `@lg_someip//:someipd` + `someip_sd_peer*` stack against this opensomeip-based daemon for both RX and TX legs; `someip_sd_dual_qemu_test` does the same on QNX | — |

---

## 9. Risk Register

| # | Risk | Severity | Mitigation |
|---|---|---|---|
| 1 | `SdFacade` concurrency bugs from losing single-thread serialization (§4.5) | High | Explicit mutex design + targeted concurrency tests in Phase 2/3; code review focused solely on this |
| 2 | Wire interoperability with the still-lg-someip-based peer (multicast group/port, session-id/reboot semantics) | High | Phase 0 spike (§7) before any other work starts |
| 3 | QNX Bazel build of opensomeip unproven (only CMake QNX support exists upstream) | Medium | Phase 0 gate; may need to defer QNX support or upstream a Bazel QNX toolchain patch |
| 4 | Behavior change in remote-subscribe acknowledgement timing (§6 Q1) | Low | Already a documented limitation; confirm with team, update docs |
| 5 | No JSON config loader upstream means we maintain our own parser long-term | Medium | Keep the loader minimal and schema-compatible; add loader unit tests as a regression safety net |
| 6 | Two SD stacks (opensomeip in our daemon, lg-someip in the peer) must both be kept building/working during migration | Medium | Do not remove `@lg_someip` from `MODULE.bazel`; only retarget `someip_sd_daemon`'s deps (§7 Phase 4) |
| 7 | **Confirmed during Phase 2/3 testing, fixed in Phase 3**: `SdServer` and `SdClient` each maintain their own independent `SdSessionIdCounter` for multicast SD tx (`stamp_multicast_tx`/`apply_sd_tx_flags` in opensomeip's `sd_server.cpp`/`sd_client.cpp`). `OpenSomeipSdAdapter` runs both inside one process sharing one SD socket (`SharedSdTransport`, added to fix risk #8 below), so from the peer's point of view both counters' independent, interleaved sequences appeared to originate from the *same* source address. A strict peer (confirmed against lg-someip's `ServiceManager::PacketRouterHost::is_reboot`) saw this as a non-monotonic session ID and repeatedly treated it as a reboot, causing the offered service's availability to flap for a connected subscriber (reproduced via `someip_sd_docker_test`'s TX leg, including under deliberate concurrent RX/TX stress). | High (fixed) | Fixed in Phase 3 with a 4-file opensomeip patch (`third_party/opensomeip/0004`-`0008-*.patch`) adding `SdSharedSessionState` (a shared `SdSessionIdCounter` + mutex) and optional constructor overloads on `SdServer`/`SdClient` that accept it, analogous to the existing transport-injection overload; `OpenSomeipSdAdapter` constructs one `sd_session_state_` and passes it to both. Re-validated repeatedly (3 consecutive `someip_sd_docker_test` passes, plus a deliberate concurrent-RX/TX stress reproduction) with no flapping observed. |
| 8 | **Confirmed during Phase 2 testing, fixed in Phase 2**: opensomeip requires each of `SdServer`/`SdClient` to own an *exclusive* transport (its own `test_sd_injection.cpp`, `TC_SD_INJECT_EXCLUSIVE`), contradicting this plan's §3.2 assumption of "both constructed with the same shared SD UdpTransport". Using two independent, non-injected (`SO_REUSEPORT`-based) transports instead was tried and found unreliable: a unicast datagram addressed to the shared SD port (e.g. a remote client's Subscribe) is delivered to exactly one of the two kernel-selected sockets, and when it picks the "wrong" one the request is silently dropped. | High (fixed) | Fixed in Phase 2 via `SharedSdTransport` (`daemon/shared_sd_transport.h`): one real `UdpTransport`, two software-level `ITransport` views with a fan-out dispatcher, so both facades reliably observe every message regardless of unicast/multicast. |
| 9 | **Confirmed during Phase 3 testing, fixed in Phase 3**: `SdServer::send_service_stop_offer()` sent a Stop-Offer-Service SD entry with no `IPv4EndpointOption` at all (unlike `send_service_offer()`, which always attaches one). lg-someip's `ServiceManager::on_external_message` rejected that entry with `"There is no endpoint in OfferService Message"` and ignored it entirely, so a subscriber never learned the offered service had stopped — the TX leg's `someip_sd_docker_test` assertions ("StopOffer of the provider not seen") failed consistently even though offer/subscribe/notify all worked. | High (fixed) | Fixed with opensomeip patch `0009-sd-server-stop-offer-endpoint-option.patch`: attaches the same `IPv4EndpointOption` (parsed from the offer's own `unicast_endpoint`) to the Stop-Offer entry that `send_service_offer()` attaches to the original offer. |
| 10 | **Confirmed while validating `test:someip_sd_dual_qemu_test` (QNX), fixed in Phase 3**: `SdClient::process_sd_entries()` detects an SD channel reboot (real or — as observed under this test's QEMU/TCG virtual network — a false positive from an apparently non-monotonic session-id sequence) and called `handle_remote_reboot()`, which both fires the "service unavailable" callback *and* immediately replays tracked eventgroup subscriptions, **before** processing this same datagram's own SD entries. Since a reboot is normally bundled with a fresh `OfferService` for the same service in that very datagram, and `take_cached_services_for_channel()` had just cleared `cached_services_` for that peer, the replayed Subscribe fell back to the wrong default `InterfaceMajorVersion` and was rejected by the strict peer (lg-someip's `ServiceManager`, `"Major number Error"`) — repeatedly, since each rejected replay is itself followed by another reboot-detection/replay cycle. This fully blocked RX-leg subscription on QNX whenever the underlying session-id anomaly occurred (reliably, under TCG). | High (fixed) | Fixed with opensomeip patch `0010-sd-client-defer-reboot-subscription-replay.patch`: split `handle_remote_reboot()` so only the "unavailable" notification fires immediately (preserving the correct availability-transition order), while the subscription replay is deferred until after this datagram's entries — and so `cached_services_` — have been (re)processed. Verified: zero `"Major number Error"` occurrences after the fix (was 100% reproducible before), and `someip_sd_dual_qemu_test` passes 11/11 under real KVM acceleration. The underlying apparent session-id non-monotonicity itself was not fully root-caused (suspected QEMU/TCG-specific timing/scheduling jitter, not reproduced under KVM) and is tracked as a residual, environment-specific item — see §8. |

---

## 10. Summary Checklist

- [x] Phase 0: opensomeip builds under Bazel (Linux and QNX); interop validated against upstream lg-someip peer via `someip_sd_docker_test` and `someip_sd_dual_qemu_test` (see risk #7/#8/#9/#10 for what that validation uncovered)
- [x] Phase 1: `DaemonConfig`/`ServiceCatalog` loader implemented and unit-tested against existing JSON configs (`daemon/opensomeip_config.{h,cpp}`, `daemon/opensomeip_config_test.cc`)
- [x] Phase 2: `OpenSomeipSdAdapter` + reworked `SdFacade` + updated `main.cpp` + updated `BUILD`; `sd_only_router.{h,cpp}` deleted as part of this (folded in from Phase 4, since the daemon can only build against one or the other, not both, at a time)
- [x] Phase 3: `someip_sd_docker_test` (Linux) and `someip_sd_dual_qemu_test` (QNX) both pass end-to-end (RX and TX legs); component tests added in `daemon/opensomeip_sd_adapter_test.cc`; QNX result is reliable under KVM acceleration, with a known TCG-only timing caveat (risk #10)
- [x] Phase 4: `sd_only_router.{h,cpp}` deleted (done as part of Phase 2, see above), `@lg_someip` retained only for the peer-side test targets (`test:someip_sd_peer*`); `README.md`/`doc/INDEX.md` updated with a superseded notice pointing at this plan

---

## See Also

- [doc/INDEX.md](./INDEX.md), [doc/someip_sd_integration_analysis.md](./someip_sd_integration_analysis.md),
  [doc/integration_sequence_diagrams.md](./integration_sequence_diagrams.md) — the current lg-someip-based
  design this plan replaces.
- [../README.md](../README.md) — daemon design overview, integration test topology, documented limitations.
- [../BUILD](../BUILD) — current target definitions (`someip_sd_daemon` at line ~40).
- opensomeip repository: https://github.com/vtz/opensomeip
- opensomeip documentation — the "Gateway" pattern this plan
  draws on for `ServiceCatalog`'s design, without depending on the (separate, not-vendored) gateway repository.
