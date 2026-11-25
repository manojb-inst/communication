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
#include "experimental/someip_sd/daemon/opensomeip_sd_adapter.h"

#include <gtest/gtest.h>

namespace score::someip_sd
{
namespace
{

/// Component-level tests for OpenSomeipSdAdapter's local-only behavior (offer bookkeeping, config lookup,
/// cleanup idempotency) — the opensomeip SD state machine (SdServer::offer_service/stop_offer_service) is
/// exercised for real, but none of these constructs call Start(), so no socket is ever bound (see
/// UdpTransport's constructor, which defers bind()/receive-thread setup to start()) and no real network
/// traffic is involved; wire-level behavior is covered by test:someip_sd_docker_test instead.
/// Mirrors the lg-someip-era coverage this migration replaces for: local offer -> routing data available
/// (via the catalog lookup), duplicate-offer rejection, and StopOffer/TTL-style cleanup (§7 step 2 of
/// doc/opensomeip_migration_plan.md).
class OpenSomeipSdAdapterTest : public ::testing::Test
{
  protected:
    static constexpr std::uint16_t kProvidedService = 0x2345U;
    static constexpr std::uint16_t kProvidedInstance = 0x0001U;
    static constexpr std::uint16_t kEventgroup = 0x0010U;
    static constexpr std::uint16_t kEvent = 0x8001U;
    static constexpr std::uint16_t kUnconfiguredService = 0x9999U;

    OpenSomeipSdAdapterTest()
    {
        config_.unicast_address = "127.0.0.1";
        config_.ip_type = "IPv4";
        // Port 0 lets the OS auto-assign an ephemeral port if the transport is ever started (not done by
        // these tests); kept distinct from any real daemon's configured SD port to avoid any possibility
        // of collision if a test runner ever did start it.
        config_.sd_config.unicast_address = "127.0.0.1";
        config_.sd_config.multicast_port = 0;

        ServiceConfigEntry provided{};
        provided.service_id = kProvidedService;
        provided.instance_id = kProvidedInstance;
        provided.is_provider = true;
        provided.port = 30999U;
        provided.events = {EventDef{kEvent, true}};
        provided.eventgroups = {EventGroupDef{kEventgroup, {kEvent}}};
        config_.services.push_back(provided);
    }

    DaemonConfig config_;
};

TEST_F(OpenSomeipSdAdapterTest, OfferServiceSucceedsForConfiguredProvider)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    EXPECT_TRUE(adapter.OfferService(kProvidedService, kProvidedInstance, 1U, 0U));
}

TEST_F(OpenSomeipSdAdapterTest, OfferServiceFailsForUnconfiguredService)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    EXPECT_FALSE(adapter.OfferService(kUnconfiguredService, kProvidedInstance, 1U, 0U));
}

TEST_F(OpenSomeipSdAdapterTest, DuplicateOfferIsRejected)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    ASSERT_TRUE(adapter.OfferService(kProvidedService, kProvidedInstance, 1U, 0U));
    EXPECT_FALSE(adapter.OfferService(kProvidedService, kProvidedInstance, 1U, 0U))
        << "opensomeip's SdServer::offer_service must reject a second offer of the same instance";
}

TEST_F(OpenSomeipSdAdapterTest, StopOfferServiceAllowsReOffering)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    ASSERT_TRUE(adapter.OfferService(kProvidedService, kProvidedInstance, 1U, 0U));

    adapter.StopOfferService(kProvidedService, kProvidedInstance, 1U, 0U);

    // If the stop offer had not actually removed the instance from SdServer's offered-service list, this
    // second OfferService call would hit the same "already offered" rejection as DuplicateOfferIsRejected.
    EXPECT_TRUE(adapter.OfferService(kProvidedService, kProvidedInstance, 1U, 0U))
        << "StopOfferService must remove the instance so it can be re-offered";
}

TEST_F(OpenSomeipSdAdapterTest, StopOfferServiceOnUnofferedInstanceDoesNotCrash)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    // No prior OfferService call for this instance; must be a safe no-op (mirrors a client sending
    // kStopOfferService for something it never offered, see SdFacade::HandleClientMessage's TODO there).
    adapter.StopOfferService(kProvidedService, kProvidedInstance, 1U, 0U);
}

TEST_F(OpenSomeipSdAdapterTest, SubscribeEventgroupFailsForUndiscoveredService)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    // No SdClient has ever discovered this (service, instance) over the wire (no network traffic occurs in
    // this test), so opensomeip's own SdClient::subscribe_eventgroup must reject it deterministically.
    EXPECT_FALSE(adapter.SubscribeEventgroup(kProvidedService, kProvidedInstance, kEventgroup));
}

TEST_F(OpenSomeipSdAdapterTest, RequestServiceAndReleaseServiceAreIdempotentAndDoNotCrash)
{
    OpenSomeipSdAdapter adapter{config_, nullptr};
    adapter.RequestService(kProvidedService, kProvidedInstance);
    adapter.RequestService(kProvidedService, kProvidedInstance);  // repeat: must not crash or double-register
    adapter.ReleaseService(kProvidedService);
    adapter.ReleaseService(kProvidedService);  // repeat after already released: must be a safe no-op
}

}  // namespace
}  // namespace score::someip_sd
