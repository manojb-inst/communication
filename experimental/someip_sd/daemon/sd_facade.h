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
#ifndef SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_SD_FACADE_H
#define SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_SD_FACADE_H

#include "experimental/someip_sd/daemon/opensomeip_sd_adapter.h"
#include "experimental/someip_sd/protocol/sd_protocol.h"

#include "score/message_passing/server_factory.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

namespace score::someip_sd
{

/// Bridges the opcode protocol (score::message_passing) to OpenSomeipSdAdapter.
///
/// Unlike the lg-someip-based implementation this replaces, there is no single multiplexer thread
/// serializing every call: OpenSomeipSdAdapter's callbacks fire from opensomeip-owned threads (the
/// SdClient/SdServer transport receive threads, the subscription-state poller), in addition to
/// score::message_passing's own connection callback threads. All per-client state is therefore protected
/// by clients_mutex_. See doc/opensomeip_migration_plan.md section 4.5.
class SdFacade final
{
  public:
    explicit SdFacade(OpenSomeipSdAdapter& adapter);
    ~SdFacade();

    SdFacade(const SdFacade&) = delete;
    SdFacade& operator=(const SdFacade&) = delete;
    SdFacade(SdFacade&&) = delete;
    SdFacade& operator=(SdFacade&&) = delete;

    bool Start();
    void Stop();

  private:
    using ServiceKey = std::pair<std::uint16_t, std::uint16_t>;

    struct Subscription
    {
        std::uint16_t service;
        std::uint16_t instance;
        std::uint16_t eventgroup;
        std::uint8_t major;
        bool sent;
    };

    struct OfferedVersion
    {
        std::uint8_t major;
        std::uint32_t minor;
    };

    struct ClientState
    {
        /// Services this client asked about via kRequestService (removed on kReleaseService / disconnect);
        /// drives which clients OnServiceAvailabilityChanged notifies.
        std::set<ServiceKey> requested;
        std::set<ServiceKey> available;
        std::vector<Subscription> subscriptions;
        /// Offered service instances with their (major, minor) version, needed again for StopOffer.
        std::map<ServiceKey, OfferedVersion> offered;
    };

    // score::message_passing connection callback threads.
    void HandleClientMessage(std::uint16_t client_id, const protocol::Message& message);
    void HandleClientDisconnect(std::uint16_t client_id);

    // OpenSomeipSdAdapter callbacks (opensomeip-owned threads), see constructor.
    void OnServiceAvailabilityChanged(std::uint16_t service_id,
                                      std::uint16_t instance_id,
                                      bool available,
                                      std::uint8_t major,
                                      std::uint32_t minor);
    void OnSubscriptionStateChanged(std::uint16_t service_id,
                                    std::uint16_t instance_id,
                                    std::uint16_t eventgroup_id,
                                    bool acknowledged);

    // Caller must already hold clients_mutex_.
    void IncrementServiceRefCount(std::uint16_t service_id);
    void DecrementServiceRefCount(std::uint16_t service_id);

    // any thread
    void Notify(std::uint16_t client_id, const protocol::Message& message);

    OpenSomeipSdAdapter& adapter_;

    score::message_passing::ServerFactory server_factory_;
    score::cpp::pmr::unique_ptr<score::message_passing::IServer> server_;

    std::atomic<std::uint16_t> next_client_id_{0x0101U};
    std::mutex connections_mutex_;
    std::map<std::uint16_t, score::message_passing::IServerConnection*> connections_;

    std::mutex clients_mutex_;
    std::map<std::uint16_t, ClientState> clients_;
    /// How many clients currently have a given service_id in their `requested` set; drives
    /// OpenSomeipSdAdapter::RequestService / ReleaseService (opensomeip tracks availability per service_id
    /// only, see OpenSomeipSdAdapter's class doc, so interest must be reference-counted here).
    std::map<std::uint16_t, int> service_refcount_;
};

}  // namespace score::someip_sd

#endif  // SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_SD_FACADE_H
