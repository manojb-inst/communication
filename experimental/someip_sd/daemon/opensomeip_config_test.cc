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

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace score::someip_sd {
namespace {

class ConfigLoaderTest : public ::testing::Test
{
  protected:
    ConfigLoaderTest() = default;

    /// Writes `content` to a uniquely-named temporary file and returns its path; removed in TearDown().
    std::string WriteTempConfig(const std::string& content)
    {
        const auto path =
            std::filesystem::temp_directory_path() /
            ("opensomeip_config_test_" + std::to_string(temp_files_.size()) + ".json");
        std::ofstream file{path};
        file << content;
        file.close();
        temp_files_.push_back(path.string());
        return path.string();
    }

    void TearDown() override
    {
        for (const auto& path : temp_files_)
        {
            std::remove(path.c_str());
        }
    }

  private:
    std::vector<std::string> temp_files_;
};

TEST_F(ConfigLoaderTest, LoadsExistingTestConfig)
{
    auto config = DaemonConfig::Load("experimental/someip_sd/test/config/sd_daemon.json");

    EXPECT_EQ(config.unicast_address, "10.0.3.1");
    EXPECT_EQ(config.ip_type, "IPv4");

    // Service discovery config
    EXPECT_EQ(config.sd_config.multicast_address, "224.244.224.245");
    EXPECT_EQ(config.sd_config.multicast_port, 30491);
    EXPECT_EQ(config.sd_config.initial_delay_min, std::chrono::milliseconds(10));
    EXPECT_EQ(config.sd_config.initial_delay_max, std::chrono::milliseconds(100));
    EXPECT_EQ(config.sd_config.repetition_base, std::chrono::milliseconds(200));
    EXPECT_EQ(config.sd_config.cyclic_offer, std::chrono::milliseconds(2000));

    // Services count
    ASSERT_EQ(config.services.size(), 2);

    // First service (consumer): 0x1234:0x5678
    {
        const auto& svc = config.services[0];
        EXPECT_EQ(svc.service_id, 0x1234);
        EXPECT_EQ(svc.instance_id, 0x5678);
        EXPECT_FALSE(svc.is_provider);
        EXPECT_EQ(svc.port, 30600);

        ASSERT_EQ(svc.events.size(), 1);
        EXPECT_EQ(svc.events[0].event_id, 0x8778);
        EXPECT_TRUE(svc.events[0].is_field);

        ASSERT_EQ(svc.eventgroups.size(), 1);
        EXPECT_EQ(svc.eventgroups[0].eventgroup_id, 0x4465);
        ASSERT_EQ(svc.eventgroups[0].event_ids.size(), 1);
        EXPECT_EQ(svc.eventgroups[0].event_ids[0], 0x8778);
    }

    // Second service (provider): 0x2345:0x0001
    {
        const auto& svc = config.services[1];
        EXPECT_EQ(svc.service_id, 0x2345);
        EXPECT_EQ(svc.instance_id, 0x0001);
        EXPECT_TRUE(svc.is_provider);
        EXPECT_EQ(svc.port, 30620);

        ASSERT_EQ(svc.events.size(), 1);
        EXPECT_EQ(svc.events[0].event_id, 0x8001);
        EXPECT_TRUE(svc.events[0].is_field);

        ASSERT_EQ(svc.eventgroups.size(), 1);
        EXPECT_EQ(svc.eventgroups[0].eventgroup_id, 0x0010);
        ASSERT_EQ(svc.eventgroups[0].event_ids.size(), 1);
        EXPECT_EQ(svc.eventgroups[0].event_ids[0], 0x8001);
    }
}

TEST_F(ConfigLoaderTest, ThrowsOnMissingFile)
{
    EXPECT_THROW(DaemonConfig::Load("/nonexistent/path/config.json"), std::runtime_error);
}

TEST_F(ConfigLoaderTest, ThrowsOnMissingUnicast)
{
    const auto path = WriteTempConfig(R"({
        "service-discovery": { "multicast": "224.244.224.245", "port": "30491" }
    })");

    EXPECT_THROW(DaemonConfig::Load(path), std::runtime_error);
}

TEST_F(ConfigLoaderTest, PropagatesUnicastAddressToSdConfig)
{
    // someip::sd::SdConfig::unicast_address picks the multicast-join interface (see
    // opensomeip_config.cpp); it must be filled from the daemon's own "unicast" field, not left at
    // SdConfig's unrelated default ("127.0.0.1").
    auto config = DaemonConfig::Load("experimental/someip_sd/test/config/sd_daemon.json");
    EXPECT_EQ(config.sd_config.unicast_address, config.unicast_address);
    EXPECT_EQ(config.sd_config.unicast_address, "10.0.3.1");
}

}  // namespace
}  // namespace score::someip_sd
