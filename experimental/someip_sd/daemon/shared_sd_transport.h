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
#ifndef SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_SHARED_SD_TRANSPORT_H
#define SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_SHARED_SD_TRANSPORT_H

#include "transport/multicast_transport.h"
#include "transport/transport.h"
#include "transport/udp_transport.h"

#include <mutex>

namespace score::someip_sd
{

/// Lets SdServer and SdClient share one real SD UDP socket instead of each binding its own socket to the
/// same port via SO_REUSEPORT (opensomeip's own default when no transport is injected).
///
/// Background: opensomeip requires each facade to own an *exclusive* transport (see opensomeip's
/// tests/test_sd_injection.cpp, "SdFacadesUseExclusiveTransports"), so SdServer and SdClient cannot be
/// constructed with literally the same someip::transport::UdpTransport instance. Without an injected
/// transport, each facade creates its own internal UdpTransport bound to the same local SD port with
/// SO_REUSEPORT, relying on the kernel to deliver a copy of every *multicast* datagram to both sockets.
/// That works for multicast SD traffic (OfferService, FindService probes, ...), but a *unicast* datagram
/// sent to that port (e.g. a remote client's Subscribe, which this repo's experimental/someip_sd daemon
/// receives as a unicast reply to its own prior unicast OfferService) is, per standard SO_REUSEPORT
/// semantics, delivered to exactly *one* of the two sockets, selected by a hash of the packet's own
/// address/port tuple — deterministically but unpredictably from this process's point of view. If that
/// hash picks the "wrong" socket (e.g. SdClient's, which has no handler for an incoming
/// SUBSCRIBE_EVENTGROUP entry), the request is silently dropped and the real peer never receives an ack.
/// This was reproduced reliably via this module's own someip_sd_docker_test (the TX leg: a remote
/// lg-someip peer subscribing to a service this daemon offers).
///
/// SharedSdTransport owns the one real socket (a plain UdpTransport) and gives each facade its own `View`
/// (itself an someip::transport::ITransport) that forwards sends directly to the real socket and receives
/// *every* incoming message via software fan-out (both views' listeners are invoked for each message),
/// eliminating the kernel-level steering ambiguity entirely. start()/stop() and multicast group membership
/// are reference-counted across the two views so the real socket is started/joined once and stopped/left
/// only once neither view needs it anymore.
class SharedSdTransport final
{
  public:
    using Endpoint = ::someip::transport::Endpoint;
    using ITransport = ::someip::transport::ITransport;
    using ITransportListener = ::someip::transport::ITransportListener;
    using IMulticastTransport = ::someip::transport::IMulticastTransport;
    using Message = ::someip::Message;
    using MessagePtr = ::someip::MessagePtr;
    using Result = ::someip::Result;

    SharedSdTransport(const Endpoint& local_endpoint, const ::someip::transport::UdpTransportConfig& config)
        : real_{local_endpoint, config}
    {
    }

    SharedSdTransport(const SharedSdTransport&) = delete;
    SharedSdTransport& operator=(const SharedSdTransport&) = delete;
    SharedSdTransport(SharedSdTransport&&) = delete;
    SharedSdTransport& operator=(SharedSdTransport&&) = delete;

    /// One per role (server, client); each is passed to the matching SdServer(config, transport) /
    /// SdClient(config, transport) constructor. Both views share the same underlying socket.
    class View final : public ITransport, public IMulticastTransport
    {
      public:
        explicit View(SharedSdTransport& parent) : parent_{parent} {}
        ~View() override
        {
            static_cast<void>(stop());
        }

        View(const View&) = delete;
        View& operator=(const View&) = delete;
        View(View&&) = delete;
        View& operator=(View&&) = delete;

        Result send_message(const Message& message, const Endpoint& endpoint) override
        {
            return parent_.real_.send_message(message, endpoint);
        }

        /// Only returns messages in polling mode; this View is always used in listener mode by SdServer /
        /// SdClient, so incoming messages never reach here (see on_message_received fan-out instead).
        MessagePtr receive_message() override
        {
            return nullptr;
        }

        Result connect(const Endpoint& endpoint) override
        {
            return parent_.real_.connect(endpoint);
        }

        Result disconnect() override
        {
            return parent_.real_.disconnect();
        }

        bool is_connected() const override
        {
            return parent_.real_.is_connected();
        }

        Endpoint get_local_endpoint() const override
        {
            return parent_.real_.get_local_endpoint();
        }

        void set_listener(ITransportListener* listener) override
        {
            std::lock_guard<std::mutex> lock{parent_.mutex_};
            listener_ = listener;
        }

        Result start() override
        {
            std::lock_guard<std::mutex> lock{parent_.mutex_};
            if (!started_)
            {
                started_ = true;
                if (parent_.start_ref_count_++ == 0)
                {
                    parent_.real_.set_listener(&parent_.dispatcher_);
                    parent_.start_result_ = parent_.real_.start();
                }
            }
            return parent_.start_result_;
        }

        Result stop() override
        {
            std::lock_guard<std::mutex> lock{parent_.mutex_};
            if (started_)
            {
                started_ = false;
                listener_ = nullptr;
                if (--parent_.start_ref_count_ == 0)
                {
                    static_cast<void>(parent_.real_.stop());
                    parent_.real_.set_listener(nullptr);
                }
            }
            return Result::SUCCESS;
        }

        bool is_running() const override
        {
            return started_;
        }

        IMulticastTransport* multicast_transport() noexcept override
        {
            return this;
        }

        Result join_multicast_group(const ::someip::platform::String<>& multicast_address) override
        {
            std::lock_guard<std::mutex> lock{parent_.mutex_};
            auto* const multicast = parent_.real_.multicast_transport();
            if (multicast == nullptr)
            {
                return Result::NOT_IMPLEMENTED;
            }
            if (!joined_)
            {
                if (parent_.join_ref_count_++ == 0)
                {
                    parent_.join_result_ = multicast->join_multicast_group(multicast_address);
                }
                joined_ = true;
            }
            return parent_.join_result_;
        }

        Result leave_multicast_group(const ::someip::platform::String<>& multicast_address) override
        {
            std::lock_guard<std::mutex> lock{parent_.mutex_};
            auto* const multicast = parent_.real_.multicast_transport();
            if (multicast == nullptr)
            {
                return Result::NOT_IMPLEMENTED;
            }
            if (joined_)
            {
                joined_ = false;
                if (--parent_.join_ref_count_ == 0)
                {
                    return multicast->leave_multicast_group(multicast_address);
                }
            }
            return Result::SUCCESS;
        }

      private:
        friend class SharedSdTransport;
        SharedSdTransport& parent_;
        ITransportListener* listener_{nullptr};
        bool started_{false};
        bool joined_{false};
    };

    View& server_view()
    {
        return server_view_;
    }

    View& client_view()
    {
        return client_view_;
    }

  private:
    /// The real transport's sole listener; forwards every event to both views' listeners.
    class Dispatcher final : public ITransportListener
    {
      public:
        explicit Dispatcher(SharedSdTransport& parent) : parent_{parent} {}

        void on_message_received(MessagePtr message, const Endpoint& sender) override
        {
            on_message_received(message, sender, Endpoint());
        }

        void on_message_received(const MessagePtr& message, const Endpoint& sender, const Endpoint& destination) override
        {
            ForEachListener([&](ITransportListener& listener) {
                listener.on_message_received(message, sender, destination);
            });
        }

        void on_connection_lost(const Endpoint& endpoint) override
        {
            ForEachListener([&](ITransportListener& listener) {
                listener.on_connection_lost(endpoint);
            });
        }

        void on_connection_established(const Endpoint& endpoint) override
        {
            ForEachListener([&](ITransportListener& listener) {
                listener.on_connection_established(endpoint);
            });
        }

        void on_error(Result error) override
        {
            ForEachListener([&](ITransportListener& listener) {
                listener.on_error(error);
            });
        }

        void on_message_rejected(const ::someip::transport::MessageRejectionInfo& info) override
        {
            ForEachListener([&](ITransportListener& listener) {
                listener.on_message_rejected(info);
            });
        }

      private:
        template <typename Func>
        void ForEachListener(Func&& func)
        {
            ITransportListener* server_listener{nullptr};
            ITransportListener* client_listener{nullptr};
            {
                std::lock_guard<std::mutex> lock{parent_.mutex_};
                server_listener = parent_.server_view_.listener_;
                client_listener = parent_.client_view_.listener_;
            }
            if (server_listener != nullptr)
            {
                func(*server_listener);
            }
            if (client_listener != nullptr)
            {
                func(*client_listener);
            }
        }

        SharedSdTransport& parent_;
    };

    ::someip::transport::UdpTransport real_;
    std::mutex mutex_;
    int start_ref_count_{0};
    Result start_result_{Result::SUCCESS};
    int join_ref_count_{0};
    Result join_result_{Result::SUCCESS};
    Dispatcher dispatcher_{*this};
    View server_view_{*this};
    View client_view_{*this};
};

}  // namespace score::someip_sd

#endif  // SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_SHARED_SD_TRANSPORT_H
