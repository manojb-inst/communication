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

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <sstream>
#include <string>

namespace score::someip_sd
{

namespace
{

/// Returns false for anything but a dotted IPv4 address; IPv6 is not supported by the PoC event module
/// (same restriction as the lg-someip-based SdOnlyRouter it replaces).
bool ParseIpv4(const std::string& text, std::array<std::uint8_t, 4U>& bytes)
{
    std::istringstream stream{text};
    for (std::size_t index = 0U; index < bytes.size(); ++index)
    {
        unsigned int value{0U};
        char separator{'.'};
        if ((index > 0U) && (!(stream >> separator) || (separator != '.')))
        {
            return false;
        }
        if (!(stream >> value) || (value > 255U))
        {
            return false;
        }
        bytes[index] = static_cast<std::uint8_t>(value);
    }
    return stream.peek() == std::char_traits<char>::eof();
}

/// Mirrors opensomeip's own (private) make_sd_transport_config() in src/sd/sd_server.cpp /
/// src/sd/sd_client.cpp, so SharedSdTransport's real socket behaves the same way their own
/// internal, non-injected transports would have (multicast interface selection, SO_REUSEPORT for a
/// clean quick-restart bind even though there is now only one real socket on this port).
::someip::transport::UdpTransportConfig MakeSdTransportConfig(const ::someip::sd::SdConfig& sd_config)
{
    ::someip::transport::UdpTransportConfig config{};
    config.reuse_port = true;
    config.multicast_interface = sd_config.unicast_address;
    return config;
}

}  // namespace

OpenSomeipSdAdapter::OpenSomeipSdAdapter(const DaemonConfig& config, EventModuleClient* event_module)
    : config_{config},
      event_module_{event_module},
      sd_transport_{::someip::transport::Endpoint{"0.0.0.0", config.sd_config.multicast_port},
                   MakeSdTransportConfig(config.sd_config)},
      sd_server_{config.sd_config, sd_transport_.server_view(), sd_session_state_},
      sd_client_{config.sd_config, sd_transport_.client_view(), sd_session_state_}
{
    sd_server_.set_subscription_accepted_callback(
        [this](std::uint16_t service_id,
              std::uint16_t instance_id,
              std::uint16_t eventgroup_id,
              const ::someip::transport::Endpoint& subscriber,
              ::someip::sd::InitialDataDelivery initial_data) {
            OnSubscriptionAccepted(service_id, instance_id, eventgroup_id, subscriber, initial_data);
        });
}

OpenSomeipSdAdapter::~OpenSomeipSdAdapter()
{
    Stop();
}

void OpenSomeipSdAdapter::SetAvailabilityCallback(AvailabilityCallback callback)
{
    availability_callback_ = std::move(callback);
}

void OpenSomeipSdAdapter::SetSubscriptionStateCallback(SubscriptionStateCallback callback)
{
    subscription_state_callback_ = std::move(callback);
}

bool OpenSomeipSdAdapter::Start()
{
    if (!sd_server_.initialize())
    {
        std::cerr << "OpenSomeipSdAdapter: SdServer initialize failed" << std::endl;
        return false;
    }
    if (!sd_client_.initialize())
    {
        std::cerr << "OpenSomeipSdAdapter: SdClient initialize failed" << std::endl;
        sd_server_.shutdown();
        return false;
    }

    poll_running_.store(true);
    poll_thread_ = std::thread{[this]() {
        PollSubscriptionStates();
    }};
    return true;
}

void OpenSomeipSdAdapter::Stop()
{
    if (poll_running_.exchange(false))
    {
        if (poll_thread_.joinable())
        {
            poll_thread_.join();
        }
    }
    sd_client_.shutdown();
    sd_server_.shutdown();
}

void OpenSomeipSdAdapter::ForwardToEventModule(const event_module_protocol::Message& message)
{
    if ((event_module_ != nullptr) && (!event_module_->Send(message)))
    {
        std::cerr << "OpenSomeipSdAdapter: event module not reachable, routing command 0x" << std::hex
                  << static_cast<std::uint32_t>(message.opcode) << std::dec << " dropped" << std::endl;
    }
}

const ServiceConfigEntry* OpenSomeipSdAdapter::FindServiceConfig(std::uint16_t service_id,
                                                                 std::uint16_t instance_id) const
{
    for (const auto& entry : config_.services)
    {
        if ((entry.service_id == service_id) && (entry.instance_id == instance_id))
        {
            return &entry;
        }
    }
    return nullptr;
}

void OpenSomeipSdAdapter::RequestService(std::uint16_t service_id, std::uint16_t instance_id)
{
    static_cast<void>(instance_id);  // SdClient tracks availability per service_id only, see class doc.

    bool need_subscribe{false};
    {
        std::lock_guard<std::mutex> lock{subscribed_services_mutex_};
        need_subscribe = subscribed_services_.insert(service_id).second;
    }
    if (need_subscribe)
    {
        sd_client_.subscribe_service(
            service_id,
            [this](const ::someip::sd::ServiceInstance& instance) {
                OnServiceAvailable(instance);
            },
            [this](const ::someip::sd::ServiceInstance& instance) {
                OnServiceUnavailable(instance);
            });
    }

    // Always probe, even if already subscribed above: a peer that started offering before we did (now in
    // its steady cyclic-offer phase, which may be minutes apart) would otherwise only be discovered on its
    // next unsolicited offer. The one-shot result is delivered through the persistent callback registered
    // above as well (opensomeip's handle_service_offer() notifies both paths for the same incoming
    // OfferService), so this callback itself does not need to do anything.
    static_cast<void>(sd_client_.find_service(
        service_id,
        [](const ::someip::platform::Vector<::someip::sd::ServiceInstance>&) {},
        std::chrono::milliseconds{2000}));
}

void OpenSomeipSdAdapter::ReleaseService(std::uint16_t service_id)
{
    bool was_subscribed{false};
    {
        std::lock_guard<std::mutex> lock{subscribed_services_mutex_};
        was_subscribed = subscribed_services_.erase(service_id) > 0U;
    }
    if (was_subscribed)
    {
        static_cast<void>(sd_client_.unsubscribe_service(service_id));
    }
}

bool OpenSomeipSdAdapter::SubscribeEventgroup(std::uint16_t service_id,
                                             std::uint16_t instance_id,
                                             std::uint16_t eventgroup_id)
{
    // The configured "unreliable" port of this consumed service: advertised to the peer in the outgoing
    // Subscribe (see the local_data_port patch in third_party/opensomeip) so its notifications arrive on
    // the same port the event module listens on (set via kAddRoute's local_port, see OnServiceAvailable).
    const auto* const config_entry = FindServiceConfig(service_id, instance_id);
    const std::uint16_t local_data_port = (config_entry != nullptr) ? config_entry->port : 0U;

    const bool ok = sd_client_.subscribe_eventgroup(service_id, instance_id, eventgroup_id, local_data_port);
    if (ok)
    {
        std::lock_guard<std::mutex> lock{tracked_subscriptions_mutex_};
        // Peers that route the SubscribeEventgroupAck back to this process (not all do — see the
        // SubscriptionStateCallback doc in the header) are picked up by PollSubscriptionStates below;
        // SdFacade itself fires the client-facing "acknowledged" notification synchronously on success.
        tracked_subscriptions_.push_back(TrackedSubscription{service_id, instance_id, eventgroup_id, false});
    }
    if (ok)
    {
        // Tell the event module to start forwarding this eventgroup's notifications to LoLa; matches the
        // lg-someip-based SdOnlyRouter's add_subscribe_route(app_id != 0) case, which (unlike the remote
        // subscriber case in OnSubscriptionAccepted) is sent immediately, not gated on the peer's ack.
        if (config_entry != nullptr)
        {
            for (const auto& eventgroup : config_entry->eventgroups)
            {
                if (eventgroup.eventgroup_id != eventgroup_id)
                {
                    continue;
                }
                for (const auto event_id : eventgroup.event_ids)
                {
                    event_module_protocol::Message message{};
                    message.opcode = event_module_protocol::Opcode::kAddSubscription;
                    message.service = service_id;
                    message.instance = instance_id;
                    message.event = event_id;
                    ForwardToEventModule(message);
                }
            }
        }
    }
    return ok;
}

void OpenSomeipSdAdapter::UnsubscribeEventgroup(std::uint16_t service_id,
                                               std::uint16_t instance_id,
                                               std::uint16_t eventgroup_id)
{
    static_cast<void>(sd_client_.unsubscribe_eventgroup(service_id, instance_id, eventgroup_id));

    {
        std::lock_guard<std::mutex> lock{tracked_subscriptions_mutex_};
        tracked_subscriptions_.erase(std::remove_if(tracked_subscriptions_.begin(),
                                                    tracked_subscriptions_.end(),
                                                    [&](const TrackedSubscription& tracked) {
                                                        return (tracked.service_id == service_id) &&
                                                               (tracked.instance_id == instance_id) &&
                                                               (tracked.eventgroup_id == eventgroup_id);
                                                    }),
                                    tracked_subscriptions_.end());
    }

    const auto* const service_entry = FindServiceConfig(service_id, instance_id);
    if (service_entry != nullptr)
    {
        for (const auto& eventgroup : service_entry->eventgroups)
        {
            if (eventgroup.eventgroup_id != eventgroup_id)
            {
                continue;
            }
            for (const auto event_id : eventgroup.event_ids)
            {
                event_module_protocol::Message message{};
                message.opcode = event_module_protocol::Opcode::kRemoveSubscription;
                message.service = service_id;
                message.instance = instance_id;
                message.event = event_id;
                ForwardToEventModule(message);
            }
        }
    }
}

bool OpenSomeipSdAdapter::OfferService(std::uint16_t service_id,
                                      std::uint16_t instance_id,
                                      std::uint8_t major,
                                      std::uint32_t minor)
{
    const auto* const service_entry = FindServiceConfig(service_id, instance_id);
    if ((service_entry == nullptr) || (service_entry->port == 0U))
    {
        std::cerr << "OpenSomeipSdAdapter: service 0x" << std::hex << service_id << "." << instance_id << std::dec
                  << " has no configured UDP port, offer not forwarded" << std::endl;
        return false;
    }

    ::someip::sd::ServiceInstance instance{service_id, instance_id, major, minor};
    std::vector<std::uint16_t> eventgroup_ids;
    for (const auto& eventgroup : service_entry->eventgroups)
    {
        eventgroup_ids.push_back(eventgroup.eventgroup_id);
    }

    const std::string unicast_endpoint = config_.unicast_address + ":" + std::to_string(service_entry->port);
    if (!sd_server_.offer_service(instance, unicast_endpoint, "", eventgroup_ids))
    {
        return false;
    }

    event_module_protocol::Message message{};
    message.opcode = event_module_protocol::Opcode::kAddProvidedService;
    message.service = service_id;
    message.instance = instance_id;
    message.local_port = service_entry->port;
    message.major = major;
    for (const auto& event : service_entry->events)
    {
        message.events.push_back(event.event_id);
        if (event.is_field)
        {
            message.fields.push_back(event.event_id);
        }
    }
    ForwardToEventModule(message);
    return true;
}

void OpenSomeipSdAdapter::StopOfferService(std::uint16_t service_id,
                                           std::uint16_t instance_id,
                                           std::uint8_t /*major*/,
                                           std::uint32_t /*minor*/)
{
    static_cast<void>(sd_server_.stop_offer_service(service_id, instance_id));

    event_module_protocol::Message message{};
    message.opcode = event_module_protocol::Opcode::kRemoveRoute;
    message.service = service_id;
    message.instance = instance_id;
    ForwardToEventModule(message);
}

void OpenSomeipSdAdapter::OnServiceAvailable(const ::someip::sd::ServiceInstance& instance)
{
    const auto* const service_entry = FindServiceConfig(instance.service_id, instance.instance_id);
    std::array<std::uint8_t, 4U> remote_ip{};
    if (ParseIpv4(instance.ip_address, remote_ip))
    {
        event_module_protocol::Message route{};
        route.opcode = event_module_protocol::Opcode::kAddRoute;
        route.service = instance.service_id;
        route.instance = instance.instance_id;
        route.remote_ip = remote_ip;
        route.remote_port = instance.port;
        if (service_entry != nullptr)
        {
            // The configured "unreliable" port of this consumed service, matching the lg-someip-based
            // SdOnlyRouter::add_route's local_udp_port parameter: the event module listens on this exact
            // port for the provider's notifications, and the port we advertise in our own outgoing
            // Subscribe (see §6 in doc/opensomeip_migration_plan.md and the opensomeip patch in
            // third_party/opensomeip) must match it.
            route.local_port = service_entry->port;
            for (const auto& event : service_entry->events)
            {
                route.events.push_back(event.event_id);
            }
        }
        ForwardToEventModule(route);
    }
    else
    {
        std::cerr << "OpenSomeipSdAdapter: remote service " << std::hex << instance.service_id << "."
                  << instance.instance_id << std::dec << " endpoint " << instance.ip_address
                  << " is not IPv4, route not forwarded to the event module" << std::endl;
    }

    if (availability_callback_)
    {
        availability_callback_(
            instance.service_id, instance.instance_id, true, instance.major_version, instance.minor_version);
    }
}

void OpenSomeipSdAdapter::OnServiceUnavailable(const ::someip::sd::ServiceInstance& instance)
{
    event_module_protocol::Message message{};
    message.opcode = event_module_protocol::Opcode::kRemoveRoute;
    message.service = instance.service_id;
    message.instance = instance.instance_id;
    ForwardToEventModule(message);

    if (availability_callback_)
    {
        availability_callback_(
            instance.service_id, instance.instance_id, false, instance.major_version, instance.minor_version);
    }
}

void OpenSomeipSdAdapter::OnSubscriptionAccepted(std::uint16_t service_id,
                                                 std::uint16_t instance_id,
                                                 std::uint16_t eventgroup_id,
                                                 const ::someip::transport::Endpoint& subscriber,
                                                 ::someip::sd::InitialDataDelivery /*initial_data*/)
{
    std::array<std::uint8_t, 4U> remote_ip{};
    if (!ParseIpv4(subscriber.get_address(), remote_ip))
    {
        std::cerr << "OpenSomeipSdAdapter: remote subscriber " << subscriber.to_string()
                  << " is not IPv4, not forwarded to the event module" << std::endl;
        return;
    }

    const auto* const service_entry = FindServiceConfig(service_id, instance_id);
    if (service_entry == nullptr)
    {
        return;
    }
    // opensomeip only reports the eventgroup id, not its member events (unlike lg-someip's ServiceRouter,
    // which invokes add_subscribe_route once per event already); look the member events up ourselves and
    // forward one kAddRemoteSubscriber per event, matching the lg-someip-based SdOnlyRouter's granularity.
    for (const auto& eventgroup : service_entry->eventgroups)
    {
        if (eventgroup.eventgroup_id != eventgroup_id)
        {
            continue;
        }
        for (const auto event_id : eventgroup.event_ids)
        {
            event_module_protocol::Message message{};
            message.opcode = event_module_protocol::Opcode::kAddRemoteSubscriber;
            message.service = service_id;
            message.instance = instance_id;
            message.event = event_id;
            message.remote_ip = remote_ip;
            message.remote_port = subscriber.get_port();
            ForwardToEventModule(message);
        }
    }
}

void OpenSomeipSdAdapter::PollSubscriptionStates()
{
    using namespace std::chrono_literals;
    while (poll_running_.load())
    {
        {
            std::lock_guard<std::mutex> lock{tracked_subscriptions_mutex_};
            for (auto& tracked : tracked_subscriptions_)
            {
                const auto state = sd_client_.get_eventgroup_subscription_state(
                    tracked.service_id, tracked.instance_id, tracked.eventgroup_id);
                const bool acknowledged = (state == ::someip::sd::SubscriptionState::SUBSCRIBED);
                if (acknowledged != tracked.last_known_acknowledged)
                {
                    tracked.last_known_acknowledged = acknowledged;
                    if (subscription_state_callback_)
                    {
                        subscription_state_callback_(
                            tracked.service_id, tracked.instance_id, tracked.eventgroup_id, acknowledged);
                    }
                }
            }
        }
        std::this_thread::sleep_for(100ms);
    }
}

}  // namespace score::someip_sd
