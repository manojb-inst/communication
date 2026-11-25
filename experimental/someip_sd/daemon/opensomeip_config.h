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
#ifndef SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_OPENSOMEIP_CONFIG_H
#define SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_OPENSOMEIP_CONFIG_H

#include "sd/sd_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace score::someip_sd
{

/// Single event definition from the JSON config.
struct EventDef {
    uint16_t event_id;
    bool is_field;
};

/// Single eventgroup definition from the JSON config.
struct EventGroupDef {
    uint16_t eventgroup_id;
    std::vector<uint16_t> event_ids;
};

/// Single service configuration from the JSON config.
struct ServiceConfigEntry {
    uint16_t service_id;
    uint16_t instance_id;
    bool is_provider;
    uint16_t port;  // unreliable (UDP) port
    std::vector<EventDef> events;
    std::vector<EventGroupDef> eventgroups;
};

/// Global daemon configuration loaded from JSON file.
struct DaemonConfig {
    std::string unicast_address;
    std::string ip_type;  // "IPv4" or "IPv6"
    ::someip::sd::SdConfig sd_config;
    std::vector<ServiceConfigEntry> services;

    /// Load configuration from a JSON file (lg-someip format).
    /// Throws std::runtime_error on parse or validation errors.
    static DaemonConfig Load(const std::string& config_file_path);
};

}  // namespace score::someip_sd

#endif  // SCORE_EXPERIMENTAL_SOMEIP_SD_DAEMON_OPENSOMEIP_CONFIG_H
