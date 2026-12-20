# SimpleGo - sg_apphost: the App host core (App host design, build step
# 1): App manager, hook registry, conflicts, the Dock's keys. Portable C,
# host tested (tests/host/test_app_host.c). See include/sg_apphost.h.
#
# SPDX-License-Identifier: AGPL-3.0

idf_component_register(
    SRCS "sg_apphost.c"
    INCLUDE_DIRS "include"
    REQUIRES sg_app_sdk
)
