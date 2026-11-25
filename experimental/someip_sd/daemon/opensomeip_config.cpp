/*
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
 */
#include "experimental/someip_sd/daemon/opensomeip_config.h"

#include "rapidjson/document.h"
#include "rapidjson/filereadstream.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <stdexcept>

namespace score::someip_sd
{

namespace {

uint32_t ParseHexString(const std::string& hex_string)
{
    if (hex_string.size() < 2 || hex_string[0] != '0' || hex_string[1] != 'x')
    {
        throw std::runtime_error("Invalid hex string format: " + hex_string + " (expected 0x...)");
    }
    return static_cast<uint32_t>(std::stoul(hex_string.substr(2), nullptr, 16));
}

uint32_t ParseDecimalString(const std::string& decimal_string)
{
    return static_cast<uint32_t>(std::stoul(decimal_string));
}

}  // namespace

DaemonConfig DaemonConfig::Load(const std::string& config_file_path)
{
    FILE* file = std::fopen(config_file_path.c_str(), "rb");
    if (!file)
    {
        throw std::runtime_error("Failed to open config file: " + config_file_path);
    }

    char buffer[65536];
    rapidjson::FileReadStream stream(file, buffer, sizeof(buffer));

    rapidjson::Document document;
    document.ParseStream(stream);
    std::fclose(file);

    if (document.HasParseError())
    {
        throw std::runtime_error("JSON parse error at offset " +
                                std::to_string(document.GetErrorOffset()));
    }

    DaemonConfig config;

    // Parse unicast address
    if (!document.HasMember("unicast"))
    {
        throw std::runtime_error("Missing required field: 'unicast'");
    }
    config.unicast_address = document["unicast"].GetString();
    // someip::sd::SdConfig uses its own unicast_address field (default "127.0.0.1") only to pick the
    // multicast-join interface (see make_sd_transport_config() in opensomeip's sd_server.cpp /
    // sd_client.cpp); propagate the daemon's configured address so SD multicast joins the right NIC.
    config.sd_config.unicast_address = config.unicast_address;

    // Parse IP type
    if (document.HasMember("iptype"))
    {
        config.ip_type = document["iptype"].GetString();
    }
    else
    {
        config.ip_type = "IPv4";
    }

    // Parse service-discovery section
    if (!document.HasMember("service-discovery"))
    {
        throw std::runtime_error("Missing required field: 'service-discovery'");
    }

    const auto& sd_section = document["service-discovery"];

    // Parse SD config fields
    if (sd_section.HasMember("multicast"))
    {
        config.sd_config.multicast_address = sd_section["multicast"].GetString();
    }

    if (sd_section.HasMember("port"))
    {
        config.sd_config.multicast_port = static_cast<uint16_t>(
            ParseDecimalString(sd_section["port"].GetString())
        );
    }

    if (sd_section.HasMember("initial_delay_min"))
    {
        config.sd_config.initial_delay_min = std::chrono::milliseconds(
            ParseDecimalString(sd_section["initial_delay_min"].GetString())
        );
    }

    if (sd_section.HasMember("initial_delay_max"))
    {
        config.sd_config.initial_delay_max = std::chrono::milliseconds(
            ParseDecimalString(sd_section["initial_delay_max"].GetString())
        );
    }

    if (sd_section.HasMember("repetitions_base_delay"))
    {
        config.sd_config.repetition_base = std::chrono::milliseconds(
            ParseDecimalString(sd_section["repetitions_base_delay"].GetString())
        );
    }

    if (sd_section.HasMember("repetitions_max"))
    {
        config.sd_config.repetition_multiplier = static_cast<uint8_t>(
            ParseDecimalString(sd_section["repetitions_max"].GetString())
        );
    }

    // Note: the JSON "ttl" field is intentionally NOT mapped to sd_config.ttl (the actual SD
    // offer/subscribe-ack lifetime). lg-someip's ConfigurationSD::ttl_ parses this same field but it is
    // never read by ServiceManager — real offers/acks use lg-someip's own hardcoded "forever" TTL
    // (16777215) regardless of this value, confirmed on the wire against the upstream lg-someip peer.
    // Mapping it literally here (as an earlier version of this loader did) produced a 3-second
    // subscription lifetime that the old daemon never actually had, causing spurious ack timeouts under
    // load; sd_config.ttl is left at opensomeip's own default (1 hour) instead.

    if (sd_section.HasMember("cyclic_offer_delay"))
    {
        config.sd_config.cyclic_offer = std::chrono::milliseconds(
            ParseDecimalString(sd_section["cyclic_offer_delay"].GetString())
        );
    }

    // Parse services section
    if (document.HasMember("services") && document["services"].IsArray())
    {
        for (const auto& service_obj : document["services"].GetArray())
        {
            ServiceConfigEntry service_entry;

            if (!service_obj.HasMember("service"))
            {
                throw std::runtime_error("Service entry missing 'service' field");
            }
            service_entry.service_id = static_cast<uint16_t>(
                ParseHexString(service_obj["service"].GetString())
            );

            if (!service_obj.HasMember("instance"))
            {
                throw std::runtime_error("Service entry missing 'instance' field");
            }
            service_entry.instance_id = static_cast<uint16_t>(
                ParseHexString(service_obj["instance"].GetString())
            );

            if (!service_obj.HasMember("is-provider"))
            {
                throw std::runtime_error("Service entry missing 'is-provider' field");
            }
            const auto& is_prov = service_obj["is-provider"].GetString();
            service_entry.is_provider = (is_prov == std::string("true"));

            if (!service_obj.HasMember("unreliable"))
            {
                throw std::runtime_error("Service entry missing 'unreliable' (port) field");
            }
            service_entry.port = static_cast<uint16_t>(
                ParseDecimalString(service_obj["unreliable"].GetString())
            );

            // Parse events
            if (service_obj.HasMember("events") && service_obj["events"].IsArray())
            {
                for (const auto& event_obj : service_obj["events"].GetArray())
                {
                    EventDef event_entry;
                    event_entry.event_id = static_cast<uint16_t>(
                        ParseHexString(event_obj["event"].GetString())
                    );

                    const auto& is_field_str = event_obj["is_field"].GetString();
                    event_entry.is_field = (is_field_str == std::string("true"));

                    service_entry.events.push_back(event_entry);
                }
            }

            // Parse eventgroups
            if (service_obj.HasMember("eventgroups") && service_obj["eventgroups"].IsArray())
            {
                for (const auto& eg_obj : service_obj["eventgroups"].GetArray())
                {
                    EventGroupDef eg_entry;
                    eg_entry.eventgroup_id = static_cast<uint16_t>(
                        ParseHexString(eg_obj["eventgroup"].GetString())
                    );

                    if (eg_obj.HasMember("events") && eg_obj["events"].IsArray())
                    {
                        for (const auto& event_id_val : eg_obj["events"].GetArray())
                        {
                            eg_entry.event_ids.push_back(
                                static_cast<uint16_t>(
                                    ParseHexString(event_id_val.GetString())
                                )
                            );
                        }
                    }

                    service_entry.eventgroups.push_back(eg_entry);
                }
            }

            config.services.push_back(service_entry);
        }
    }

    return config;
}

}  // namespace score::someip_sd
