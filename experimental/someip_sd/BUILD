# *******************************************************************************
# Copyright (c) 2026 Contributors to the Eclipse Foundation
#
# See the NOTICE file(s) distributed with this work for additional
# information regarding copyright ownership.
#
# This program and the accompanying materials are made available under the
# terms of the Apache License Version 2.0 which is available at
# https://www.apache.org/licenses/LICENSE-2.0
#
# SPDX-License-Identifier: Apache-2.0
# *******************************************************************************

load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library")
load("//score/mw:common_features.bzl", "COMPILER_WARNING_FEATURES")

# Experimental SOME/IP service discovery prototype. The SD daemon (someip_sd_daemon) is based on
# opensomeip's SdServer/SdClient; the lg-someip stack is kept only for the peer-side test binaries under
# //experimental/someip_sd/test (someip_sd_peer*), which emulate an upstream SOME/IP node during
# integration testing. See doc/opensomeip_migration_plan.md.
# Not part of the product, see notes in the design discussion.

_LINUX_OR_QNX = select({
    "@platforms//os:linux": [],
    "@platforms//os:qnx": [],
    "//conditions:default": ["@platforms//:incompatible"],
})

cc_library(
    name = "sd_protocol",
    hdrs = [
        "protocol/event_module_protocol.h",
        "protocol/sd_protocol.h",
    ],
    features = COMPILER_WARNING_FEATURES,
    visibility = [
        "//experimental/someip_sd/benchmark:__pkg__",
        "//experimental/someip_sd/iosock_event_module:__pkg__",
    ],
)

cc_library(
    name = "opensomeip_config",
    srcs = ["daemon/opensomeip_config.cpp"],
    hdrs = ["daemon/opensomeip_config.h"],
    features = COMPILER_WARNING_FEATURES,
    deps = [
        "@opensomeip//:opensomeip",
        "@rapidjson//:rapidjson",
    ],
)

cc_test(
    name = "opensomeip_config_test",
    srcs = ["daemon/opensomeip_config_test.cc"],
    data = ["//experimental/someip_sd/test:config/sd_daemon.json"],
    features = COMPILER_WARNING_FEATURES,
    deps = [
        ":opensomeip_config",
        "@googletest//:gtest_main",
    ],
)

cc_library(
    name = "opensomeip_sd_adapter",
    srcs = ["daemon/opensomeip_sd_adapter.cpp"],
    hdrs = [
        "daemon/opensomeip_sd_adapter.h",
        "daemon/shared_sd_transport.h",
    ],
    features = COMPILER_WARNING_FEATURES,
    deps = [
        ":event_module_client",
        ":opensomeip_config",
        ":sd_protocol",
        "@opensomeip//:opensomeip",
    ],
)

cc_test(
    name = "opensomeip_sd_adapter_test",
    srcs = ["daemon/opensomeip_sd_adapter_test.cc"],
    features = COMPILER_WARNING_FEATURES,
    deps = [
        ":opensomeip_sd_adapter",
        "@googletest//:gtest_main",
    ],
)

cc_library(
    name = "event_module_client",
    srcs = ["daemon/event_module_client.cpp"],
    hdrs = ["daemon/event_module_client.h"],
    features = COMPILER_WARNING_FEATURES,
    deps = [
        ":sd_protocol",
        "//score/message_passing",
    ],
)

cc_binary(
    name = "someip_sd_daemon",
    srcs = [
        "daemon/main.cpp",
        "daemon/sd_facade.cpp",
        "daemon/sd_facade.h",
    ],
    features = COMPILER_WARNING_FEATURES,
    # opensomeip's UdpTransport calls raw POSIX socket functions (socket/bind/setsockopt/sendto/recvmsg/
    # inet_addr/inet_ntop/inet_pton/shutdown/getsockname); on QNX those live in libsocket and are not linked
    # by default, unlike on Linux glibc (same reason someip_event_module below needs this).
    linkopts = select({
        "@platforms//os:qnx": ["-lsocket"],
        "//conditions:default": [],
    }),
    target_compatible_with = _LINUX_OR_QNX,
    visibility = [
        "//experimental/someip_sd/benchmark:__pkg__",
        "//experimental/someip_sd/test:__pkg__",
    ],
    deps = [
        ":event_module_client",
        ":opensomeip_config",
        ":opensomeip_sd_adapter",
        ":sd_protocol",
        "//score/message_passing",
    ],
)

# User-space stand-in for the io-sock event module: SOME/IP notifications (UDP) -> LoLa events.
cc_binary(
    name = "someip_event_module",
    srcs = [
        "event_module/event_module.cpp",
        "event_module/event_module.h",
        "event_module/main.cpp",
    ],
    features = COMPILER_WARNING_FEATURES,
    linkopts = select({
        "@platforms//os:qnx": ["-lsocket"],
        "//conditions:default": [],
    }),
    target_compatible_with = _LINUX_OR_QNX,
    visibility = [
        "//experimental/someip_sd/benchmark:__pkg__",
        "//experimental/someip_sd/test:__pkg__",
    ],
    deps = [
        ":sd_protocol",
        "//score/message_passing",
        "//score/mw/com",
    ],
)

cc_library(
    name = "sd_client",
    srcs = ["client/sd_client.cpp"],
    hdrs = ["client/sd_client.h"],
    features = COMPILER_WARNING_FEATURES,
    visibility = ["//experimental/someip_sd/benchmark:__pkg__"],
    deps = [
        ":sd_protocol",
        "//score/message_passing",
    ],
)

cc_binary(
    name = "someip_sd_test_provider",
    srcs = ["client/test_provider.cpp"],
    features = COMPILER_WARNING_FEATURES,
    target_compatible_with = _LINUX_OR_QNX,
    visibility = ["//experimental/someip_sd/test:__pkg__"],
    deps = [
        ":sd_client",
        ":sd_protocol",
        "//score/mw/com",
    ],
)

cc_binary(
    name = "someip_sd_test_client",
    srcs = ["client/test_client.cpp"],
    features = COMPILER_WARNING_FEATURES,
    target_compatible_with = _LINUX_OR_QNX,
    visibility = ["//experimental/someip_sd/test:__pkg__"],
    deps = [
        ":sd_client",
        ":sd_protocol",
        "//score/mw/com",
    ],
)
