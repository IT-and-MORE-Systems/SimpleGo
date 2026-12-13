# SimpleGo - sg_markdown: the SimpleX message format (a port of the
# client's Markdown.hs), no allocation, host tested
# (tests/host/test_sg_markdown.c). See include/sg_markdown.h.
#
# SPDX-License-Identifier: AGPL-3.0

idf_component_register(
    SRCS
        "sg_markdown.c"
    INCLUDE_DIRS
        "include"
)
