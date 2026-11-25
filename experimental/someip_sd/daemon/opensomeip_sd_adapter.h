/********************************************************************************
 * Copyright (c) 2026 Contributors to the Eclipse Foundation
 *
 * See the NOTICE file(s) distributed with this work for additional
 * information regarding copyright ownership.
 *
 * This program and the accompanying materials are made available under the
 * terms of the Apache License Version 2.0 which is available at
 * https://www.apache.org/licenses/LICENSE-2.0
 *
 * SPDX-License-Identifier: Apache-2.0
 ********************************************************************************/
#ifndef SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_OPENSOMEIP_SD_ADAPTER_H
#define SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_OPENSOMEIP_SD_ADAPTER_H

#include "experimental/someip_sd/daemon/event_module_client.h"
#include "experimental/someip_sd/daemon/opensomeip_config.h"
#include "experimental/someip_sd/daemon/shared_sd_transport.h"

#include "sd/sd_client.h"
#include "sd/sd_server.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace score::someip_sd
{

/// Replaces lg-someip's ServiceManager and SdOnlyRouter: owns one opensomeip SdServer (offering services,
/// accepting eventgroup subscriptions) and one SdClient (finding services, subscribing to eventgroups), and
/// turns their callbacks into the two kinds of notifications SdFacade and the event module need.
/// See doc/opensomeip_migration_plan.md section 3.2 and 4.
///
/// SdServer/SdClient each require an *exclusive* transport instance (opensomeip's own
/// test_sd_injection.cpp, "TC_SD_INJECT_EXCLUSIVE"), so this adapter cannot construct them with literally
/// the same someip::transport::UdpTransport. Unlike the plan's §3.2 suggestion ("both constructed with the
/// same shared SD UdpTransport"), using opensomeip's own default (non-injected, SO_REUSEPORT-based)
/// transport for each was tried and found to be unreliable: a unicast datagram addressed to the shared SD
/// port (e.g. a remote client's Subscribe to a service this daemon offers) is, per standard SO_REUSEPORT
/// semantics, delivered to exactly *one* of the two sockets, and when the kernel picks the "wrong" one
/// (SdClient's, which has no handler for an incoming SUBSCRIBE_EVENTGROUP entry) the request is silently
/// dropped — reproduced reliably via this module's own someip_sd_docker_test. This adapter instead uses
/// SharedSdTransport (see shared_sd_transport.h), which owns the one real socket and gives SdServer/
/// SdClient each an injectable `View` that fans incoming messages out to both in software, removing the
/// kernel-level ambiguity.
///
/// That fix in turn surfaced a second, related issue: once both facades reliably share one source address,
/// their *independent* SD session-id counters (each used for cyclic multicast tx) interleave into what the
/// peer sees as one non-monotonic sequence, which a strict peer (confirmed against lg-someip's
/// ServiceManager) intermittently misreads as a reboot, flapping the offered service's availability for a
/// connected subscriber. Fixed with a third opensomeip patch (`SdSharedSessionState`, see
/// third_party/opensomeip/000{4-8}-*.patch) giving both facades a shared counter/mutex via
/// `sd_session_state_` below, instead of each defaulting to its own.
class OpenSomeipSdAdapter final
{
  public:
    using ServiceKey = std::pair<std::uint16_t, std::uint16_t>;  // (service_id, instance_id)

    /// Invoked (from an opensomeip-owned thread) whenever the availability of a remote service this adapter
    /// is tracking (see RequestService) changes. `available` false means TTL expired / StopOffer received.
    using AvailabilityCallback = std::function<void(std::uint16_t service_id,
                                                    std::uint16_t instance_id,
                                                    bool available,
                                                    std::uint8_t major,
                                                    std::uint32_t minor)>;

    /// Invoked (from this adapter's polling thread, see PollSubscriptionStates) only if a peer's real
    /// SubscribeEventgroupAck is actually observed by *this* SdClient after a successful SubscribeEventgroup
    /// (which SdFacade already treats as acknowledged synchronously, see sd_facade.cpp): the ack is then
    /// used only to detect a *later* rejection/loss, not to signal the initial "acknowledged" transition.
    /// opensomeip has no push notification for this on the client side, only the poll-based
    /// get_eventgroup_subscription_state() — and some peers (confirmed against lg-someip's ServiceManager)
    /// route the SD ack to the client's declared data-notification endpoint (see
    /// SubscribeEventgroup's local_data_port), not back to this SdClient's own SD socket, so for those
    /// peers this callback never fires again after the initial synchronous "acknowledged" notification.
    using SubscriptionStateCallback = std::function<
        void(std::uint16_t service_id, std::uint16_t instance_id, std::uint16_t eventgroup_id, bool acknowledged)>;

    /// `event_module` may be null (routing commands are then only logged), mirroring SdOnlyRouter's behavior.
    /// `config` must outlive this adapter.
    OpenSomeipSdAdapter(const DaemonConfig& config, EventModuleClient* event_module);
    ~OpenSomeipSdAdapter();

    OpenSomeipSdAdapter(const OpenSomeipSdAdapter&) = delete;
    OpenSomeipSdAdapter& operator=(const OpenSomeipSdAdapter&) = delete;
    OpenSomeipSdAdapter(OpenSomeipSdAdapter&&) = delete;
    OpenSomeipSdAdapter& operator=(OpenSomeipSdAdapter&&) = delete;

    /// Must be called before Start().
    void SetAvailabilityCallback(AvailabilityCallback callback);
    void SetSubscriptionStateCallback(SubscriptionStateCallback callback);

    /// Initializes and starts the SdServer/SdClient (and, internally, their transports) and the
    /// subscription-state poller thread. Returns false on failure.
    bool Start();
    void Stop();

    // --- Entry points called by SdFacade in reaction to client protocol messages, see sd_facade.cpp ---

    /// Starts (or confirms) persistent availability tracking of service_id, and actively probes the network
    /// once. Safe to call repeatedly / for the same service_id from several clients; must be paired with a
    /// matching ReleaseService() once no client needs it anymore.
    /// Note: opensomeip's SdClient tracks availability per service_id only (any instance), not per
    /// (service_id, instance_id) pair, so instance_id is only used for the resulting notifications.
    void RequestService(std::uint16_t service_id, std::uint16_t instance_id);

    /// Stops availability tracking of service_id once the last interested client released it (reference
    /// counting is done by the caller, see SdFacade).
    void ReleaseService(std::uint16_t service_id);

    /// Subscribes to the given eventgroup of a (service, instance) that must already be known as available.
    /// Returns false if opensomeip rejected the request synchronously (not yet discovered, no SD unicast
    /// endpoint negotiated yet, ...).
    bool SubscribeEventgroup(std::uint16_t service_id, std::uint16_t instance_id, std::uint16_t eventgroup_id);
    void UnsubscribeEventgroup(std::uint16_t service_id, std::uint16_t instance_id, std::uint16_t eventgroup_id);

    /// Offers a locally provided service instance using the port/eventgroups from the loaded ServiceCatalog
    /// (DaemonConfig::services); sends EventModuleClient::Send(kAddProvidedService) itself on success, see
    /// doc/opensomeip_migration_plan.md section 4.2. Returns false if the service is not in the catalog or
    /// opensomeip rejected the offer (e.g. already offered).
    bool OfferService(std::uint16_t service_id, std::uint16_t instance_id, std::uint8_t major, std::uint32_t minor);
    void StopOfferService(std::uint16_t service_id,
                          std::uint16_t instance_id,
                          std::uint8_t major,
                          std::uint32_t minor);

  private:
    struct TrackedSubscription
    {
        std::uint16_t service_id;
        std::uint16_t instance_id;
        std::uint16_t eventgroup_id;
        bool last_known_acknowledged{false};
    };

    void ForwardToEventModule(const event_module_protocol::Message& message);
    const ServiceConfigEntry* FindServiceConfig(std::uint16_t service_id, std::uint16_t instance_id) const;

    // SdClient callbacks (opensomeip-owned thread).
    void OnServiceAvailable(const ::someip::sd::ServiceInstance& instance);
    void OnServiceUnavailable(const ::someip::sd::ServiceInstance& instance);
    // SdServer callback (opensomeip-owned thread).
    void OnSubscriptionAccepted(std::uint16_t service_id,
                                std::uint16_t instance_id,
                                std::uint16_t eventgroup_id,
                                const ::someip::transport::Endpoint& subscriber,
                                ::someip::sd::InitialDataDelivery initial_data);

    // Runs on poll_thread_ until Stop(); see SubscriptionStateCallback.
    void PollSubscriptionStates();

    const DaemonConfig& config_;
    EventModuleClient* const event_module_;

    SharedSdTransport sd_transport_;
    ::someip::sd::SdSharedSessionState sd_session_state_;
    ::someip::sd::SdServer sd_server_;
    ::someip::sd::SdClient sd_client_;

    AvailabilityCallback availability_callback_;
    SubscriptionStateCallback subscription_state_callback_;

    std::mutex subscribed_services_mutex_;
    std::set<std::uint16_t> subscribed_services_;  // service ids already passed to SdClient::subscribe_service

    std::mutex tracked_subscriptions_mutex_;
    std::vector<TrackedSubscription> tracked_subscriptions_;

    std::atomic<bool> poll_running_{false};
    std::thread poll_thread_;
};

}  // namespace score::someip_sd

#endif  // SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_OPENSOMEIP_SD_ADAPTER_H
