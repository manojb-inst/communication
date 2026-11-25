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
#include "experimental/someip_sd/daemon/sd_facade.h"

// Not exported by //score/message_passing (restricted visibility), available transitively.
#include "score/message_passing/i_server_connection.h"

#include <algorithm>
#include <iostream>
#include <iterator>
#include <utility>
#include <variant>

namespace score::someip_sd
{

namespace
{

using score::message_passing::IServerConnection;
using score::message_passing::UserData;

const score::message_passing::ServiceProtocolConfig kProtocolConfig{protocol::kServiceIdentifier,
                                                                    protocol::kMessageSize,
                                                                    protocol::kMessageSize,
                                                                    protocol::kMessageSize};
const score::message_passing::IServerFactory::ServerConfig kServerConfig{64U, 8U, 64U};

std::uint16_t ClientIdOf(IServerConnection& connection)
{
    return static_cast<std::uint16_t>(std::get<std::uintptr_t>(connection.GetUserData()));
}

}  // namespace

SdFacade::SdFacade(OpenSomeipSdAdapter& adapter) : adapter_{adapter}
{
    adapter_.SetAvailabilityCallback(
        [this](std::uint16_t service_id, std::uint16_t instance_id, bool available, std::uint8_t major,
              std::uint32_t minor) {
            OnServiceAvailabilityChanged(service_id, instance_id, available, major, minor);
        });
    adapter_.SetSubscriptionStateCallback(
        [this](std::uint16_t service_id, std::uint16_t instance_id, std::uint16_t eventgroup_id, bool acknowledged) {
            OnSubscriptionStateChanged(service_id, instance_id, eventgroup_id, acknowledged);
        });
}

SdFacade::~SdFacade()
{
    Stop();
}

bool SdFacade::Start()
{
    server_ = server_factory_.Create(kProtocolConfig, kServerConfig);
    if (!server_)
    {
        return false;
    }

    auto connect_callback =
        [this](IServerConnection& connection) -> score::cpp::expected<UserData, score::os::Error> {
        const auto client_id = next_client_id_.fetch_add(1U);
        {
            std::lock_guard<std::mutex> lock{connections_mutex_};
            connections_[client_id] = &connection;
        }
        std::cout << "SdFacade: client 0x" << std::hex << client_id << std::dec << " connected (pid "
                  << connection.GetClientIdentity().pid << ")" << std::endl;
        return UserData{std::in_place_type<std::uintptr_t>, client_id};
    };

    auto disconnect_callback = [this](IServerConnection& connection) {
        const auto client_id = ClientIdOf(connection);
        {
            std::lock_guard<std::mutex> lock{connections_mutex_};
            connections_.erase(client_id);
        }
        HandleClientDisconnect(client_id);
    };

    auto sent_callback = [this](IServerConnection& connection,
                                score::cpp::span<const std::uint8_t> data) -> score::cpp::expected_blank<score::os::Error> {
        const auto message = protocol::Decode(data.data(), data.size());
        if (!message.has_value())
        {
            std::cerr << "SdFacade: invalid message dropped" << std::endl;
            return {};
        }
        HandleClientMessage(ClientIdOf(connection), message.value());
        return {};
    };

    auto sent_with_reply_callback =
        [](IServerConnection& connection,
           score::cpp::span<const std::uint8_t> data) -> score::cpp::expected_blank<score::os::Error> {
        const auto message = protocol::Decode(data.data(), data.size());
        if ((!message.has_value()) || (message->opcode != protocol::Opcode::kRegister))
        {
            return score::cpp::make_unexpected(score::os::Error::createUnspecifiedError());
        }
        protocol::Message reply{};
        reply.opcode = protocol::Opcode::kRegister;
        reply.client_id = ClientIdOf(connection);
        const auto buffer = protocol::Encode(reply);
        return connection.Reply(score::cpp::span<const std::uint8_t>{buffer.data(), buffer.size()});
    };

    const auto result = server_->StartListening(std::move(connect_callback),
                                                std::move(disconnect_callback),
                                                std::move(sent_callback),
                                                std::move(sent_with_reply_callback));
    return result.has_value();
}

void SdFacade::Stop()
{
    if (server_)
    {
        server_->StopListening();
        server_.reset();
    }
}

void SdFacade::IncrementServiceRefCount(std::uint16_t service_id)
{
    ++service_refcount_[service_id];
}

void SdFacade::DecrementServiceRefCount(std::uint16_t service_id)
{
    const auto found = service_refcount_.find(service_id);
    if (found == service_refcount_.end())
    {
        return;
    }
    if (--(found->second) <= 0)
    {
        service_refcount_.erase(found);
        adapter_.ReleaseService(service_id);
    }
}

void SdFacade::HandleClientMessage(std::uint16_t client_id, const protocol::Message& message)
{
    std::lock_guard<std::mutex> lock{clients_mutex_};
    auto& client = clients_[client_id];
    const ServiceKey key{message.service, message.instance};
    auto& subscriptions = client.subscriptions;
    const auto matches = [&message](const Subscription& subscription) {
        return (subscription.service == message.service) && (subscription.instance == message.instance) &&
               (subscription.eventgroup == message.eventgroup);
    };

    std::cout << "SdFacade: client 0x" << std::hex << client_id << " opcode 0x"
              << static_cast<std::uint32_t>(message.opcode) << " " << message.service << "." << message.instance
              << " eventgroup " << message.eventgroup << std::dec << std::endl;

    switch (message.opcode)
    {
        case protocol::Opcode::kRequestService:
            if (client.requested.insert(key).second)
            {
                IncrementServiceRefCount(message.service);
            }
            adapter_.RequestService(message.service, message.instance);
            // Already known available (e.g. discovered on behalf of another client earlier)? Notify now;
            // OnServiceAvailabilityChanged only fires on a *transition*, so this client would otherwise
            // never learn about it.
            if (client.available.count(key) != 0U)
            {
                protocol::Message notification{};
                notification.opcode = protocol::Opcode::kAvailability;
                notification.service = message.service;
                notification.instance = message.instance;
                notification.flag = 1U;
                Notify(client_id, notification);
            }
            break;
        case protocol::Opcode::kReleaseService:
            for (const auto& subscription : subscriptions)
            {
                if ((subscription.service == message.service) && (subscription.instance == message.instance) &&
                    subscription.sent)
                {
                    adapter_.UnsubscribeEventgroup(
                        subscription.service, subscription.instance, subscription.eventgroup);
                }
            }
            subscriptions.erase(std::remove_if(subscriptions.begin(),
                                               subscriptions.end(),
                                               [&message](const Subscription& subscription) {
                                                   return (subscription.service == message.service) &&
                                                          (subscription.instance == message.instance);
                                               }),
                                subscriptions.end());
            client.available.erase(key);
            if (client.requested.erase(key) > 0U)
            {
                DecrementServiceRefCount(message.service);
            }
            break;
        case protocol::Opcode::kSubscribe:
        {
            auto found = std::find_if(subscriptions.begin(), subscriptions.end(), matches);
            if (found == subscriptions.end())
            {
                subscriptions.push_back(
                    Subscription{message.service, message.instance, message.eventgroup, message.major, false});
                found = std::prev(subscriptions.end());
            }
            // opensomeip only accepts subscribing to an already-discovered service.
            if ((!found->sent) && (client.available.count(key) != 0U))
            {
                if (adapter_.SubscribeEventgroup(message.service, message.instance, message.eventgroup))
                {
                    found->sent = true;
                    // Reported as acknowledged synchronously, not gated on the peer's real
                    // SubscribeEventgroupAck: some peers (confirmed against lg-someip's ServiceManager)
                    // route that ack to the eventgroup's declared data endpoint rather than back to our own
                    // SdClient, so waiting for OnSubscriptionStateChanged here could wait forever even
                    // though the peer already started sending notifications. See
                    // OpenSomeipSdAdapter::SubscriptionStateCallback's doc for the full explanation.
                    protocol::Message acked{};
                    acked.opcode = protocol::Opcode::kSubscriptionState;
                    acked.service = message.service;
                    acked.instance = message.instance;
                    acked.eventgroup = message.eventgroup;
                    acked.flag = 1U;
                    Notify(client_id, acked);
                }
            }
            break;
        }
        case protocol::Opcode::kUnsubscribe:
        {
            const auto found = std::find_if(subscriptions.begin(), subscriptions.end(), matches);
            if (found != subscriptions.end())
            {
                if (found->sent)
                {
                    adapter_.UnsubscribeEventgroup(found->service, found->instance, found->eventgroup);
                }
                subscriptions.erase(found);
            }
            break;
        }
        case protocol::Opcode::kOfferService:
            if (client.offered.count(key) == 0U)
            {
                if (adapter_.OfferService(message.service, message.instance, message.major, message.minor))
                {
                    client.offered[key] = OfferedVersion{message.major, message.minor};
                }
            }
            break;
        case protocol::Opcode::kStopOfferService:
        {
            const auto found = client.offered.find(key);
            if (found != client.offered.end())
            {
                adapter_.StopOfferService(
                    message.service, message.instance, found->second.major, found->second.minor);
                client.offered.erase(found);
            }
            break;
        }
        case protocol::Opcode::kRegister:
        case protocol::Opcode::kAvailability:
        case protocol::Opcode::kSubscriptionState:
        default:
            std::cerr << "SdFacade: unexpected opcode from client 0x" << std::hex << client_id << std::dec
                      << std::endl;
            break;
    }
}

void SdFacade::HandleClientDisconnect(std::uint16_t client_id)
{
    std::cout << "SdFacade: client 0x" << std::hex << client_id << std::dec << " disconnected" << std::endl;

    std::lock_guard<std::mutex> lock{clients_mutex_};
    const auto found = clients_.find(client_id);
    if (found != clients_.end())
    {
        for (const auto& subscription : found->second.subscriptions)
        {
            if (subscription.sent)
            {
                adapter_.UnsubscribeEventgroup(subscription.service, subscription.instance, subscription.eventgroup);
            }
        }
        for (const auto& offer : found->second.offered)
        {
            adapter_.StopOfferService(offer.first.first, offer.first.second, offer.second.major, offer.second.minor);
        }
        for (const auto& key : found->second.requested)
        {
            DecrementServiceRefCount(key.first);
        }
        clients_.erase(found);
    }
}

void SdFacade::OnServiceAvailabilityChanged(std::uint16_t service_id,
                                           std::uint16_t instance_id,
                                           bool available,
                                           std::uint8_t major,
                                           std::uint32_t minor)
{
    const ServiceKey key{service_id, instance_id};
    std::lock_guard<std::mutex> lock{clients_mutex_};
    for (auto& client_entry : clients_)
    {
        const auto client_id = client_entry.first;
        auto& client = client_entry.second;
        if (client.requested.count(key) == 0U)
        {
            continue;
        }
        const bool was_available = client.available.count(key) != 0U;
        if (available == was_available)
        {
            continue;
        }

        protocol::Message notification{};
        notification.opcode = protocol::Opcode::kAvailability;
        notification.service = service_id;
        notification.instance = instance_id;
        notification.major = major;
        notification.minor = minor;
        notification.flag = available ? 1U : 0U;
        Notify(client_id, notification);

        if (available)
        {
            client.available.insert(key);
        }
        else
        {
            client.available.erase(key);
        }

        for (auto& subscription : client.subscriptions)
        {
            if ((subscription.service != service_id) || (subscription.instance != instance_id))
            {
                continue;
            }
            if (available && (!subscription.sent))
            {
                if (adapter_.SubscribeEventgroup(service_id, instance_id, subscription.eventgroup))
                {
                    subscription.sent = true;
                    // See the identical comment in HandleClientMessage's kSubscribe case: reported as
                    // acknowledged synchronously rather than waiting on the peer's real ack.
                    protocol::Message acked{};
                    acked.opcode = protocol::Opcode::kSubscriptionState;
                    acked.service = service_id;
                    acked.instance = instance_id;
                    acked.eventgroup = subscription.eventgroup;
                    acked.flag = 1U;
                    Notify(client_id, acked);
                }
            }
            else if ((!available) && subscription.sent)
            {
                // Re-subscribed automatically once the service becomes available again.
                subscription.sent = false;
                protocol::Message lost{};
                lost.opcode = protocol::Opcode::kSubscriptionState;
                lost.service = subscription.service;
                lost.instance = subscription.instance;
                lost.eventgroup = subscription.eventgroup;
                Notify(client_id, lost);
            }
        }
    }
}

void SdFacade::OnSubscriptionStateChanged(std::uint16_t service_id,
                                         std::uint16_t instance_id,
                                         std::uint16_t eventgroup_id,
                                         bool acknowledged)
{
    std::lock_guard<std::mutex> lock{clients_mutex_};
    for (const auto& client_entry : clients_)
    {
        for (const auto& subscription : client_entry.second.subscriptions)
        {
            if ((subscription.service == service_id) && (subscription.instance == instance_id) &&
                (subscription.eventgroup == eventgroup_id) && subscription.sent)
            {
                protocol::Message notification{};
                notification.opcode = protocol::Opcode::kSubscriptionState;
                notification.service = service_id;
                notification.instance = instance_id;
                notification.eventgroup = eventgroup_id;
                notification.flag = acknowledged ? 1U : 0U;
                Notify(client_entry.first, notification);
            }
        }
    }
}

void SdFacade::Notify(std::uint16_t client_id, const protocol::Message& message)
{
    const auto buffer = protocol::Encode(message);
    std::lock_guard<std::mutex> lock{connections_mutex_};
    const auto found = connections_.find(client_id);
    if (found != connections_.end())
    {
        static_cast<void>(found->second->Notify(score::cpp::span<const std::uint8_t>{buffer.data(), buffer.size()}));
    }
}

}  // namespace score::someip_sd
