# SPDX-License-Identifier: Apache-2.0
#
# emu_net.cmake - the IP stack, for any platform that wants it.
#
# This was inside the F746's CMakeLists, which made networking a property
# of one board. It is not: the port in src/net reaches the hardware
# through board.h and nothing else -- the comment there already said that
# "is the whole of their platform dependency, which is what lets the same
# stack build for either Nucleo" -- and lwIP itself never includes
# board.h. The F446 simply had no EMU_NET option to turn on, and the N6
# would have needed a third copy of this block to get one.
#
# What *is* per-platform is the upload path behind it: emu_net_image_*
# writes to a flash arena, and gdb's `load` writes through the same, so a
# part with no internal flash implements those differently or not at all.
# Those are functions in the platform's main.c, not build wiring.
#
# Usage, after the target exists:
#
#   include(${CMAKE_SOURCE_DIR}/cmake/emu_net.cmake)
#   emu_net_attach(emu-stm32f746)
#
# The caller declares option(EMU_NET ...) with whatever default suits the
# board, because whether a board *should* default to giving its console
# away is a board question.

#
# Which link layer carries it.
#
# **PPP is the default and SLIP is kept buildable**, because the two
# differ in what the *host* end needs rather than in what the board does:
# SLIP is a framing rule and scripts/slip-tun.py implements it in thirty
# lines over a TUN device, needing no privilege after a one-time setup;
# PPP is a negotiation (LCP, then IPCP) and the host end is pppd, which
# wants root every session. That was the exact thing slip-tun.py was
# written to escape, so the choice is a real one and not a migration.
#
# What PPP buys is that both ends *agree* -- addresses are negotiated
# rather than compiled in on one side and configured on the other, a
# dropped link is detected instead of silently swallowing frames, and
# any host with pppd can talk to the board without a bespoke script.
#
# **eth is the part's own**, where it has one: the controller and the PHY of
# the F746's Nucleo, and a TAP device on the host. It carries Ethernet frames
# (src/net/emu_ether.h), needs nothing set up at the other end but a cable, and
# leaves the UART to the console.
#
# **usb is a cable too, to the board's own USB connector**, and the PC finds a
# network card at the end of it (cmake/tinyusb.cmake). There are two ends, so
# the addresses are the two below, and the board is the DHCP server that gives
# the PC its own. Ethernet frames as well: EMU_NET_ETHER is both of them, and
# EMU_NET_USB this one.
#
set(EMU_NET_LINK "ppp" CACHE STRING
    "What carries the network: ppp or slip, over the console's UART, eth or usb")
set_property(CACHE EMU_NET_LINK PROPERTY STRINGS ppp slip eth usb)

set(EMU_NET_ETHER FALSE)
set(EMU_NET_USB FALSE)
if(EMU_NET_LINK STREQUAL "eth")
    set(EMU_NET_ETHER TRUE)
elseif(EMU_NET_LINK STREQUAL "usb")
    set(EMU_NET_ETHER TRUE)
    set(EMU_NET_USB TRUE)
endif()

set(EMU_NET_ADDR "192.168.7.2"   CACHE STRING
    "Board IP address; on Ethernet, where no DHCP server answers")
set(EMU_NET_PEER "192.168.7.1"   CACHE STRING "Host IP address")
set(EMU_NET_MASK "255.255.255.0" CACHE STRING "Netmask")
set(EMU_PINS_PORT "5850" CACHE STRING
    "UDP port of the host that a guest part's outputs are reported to")

function(emu_net_attach tgt)
    include(${CMAKE_SOURCE_DIR}/cmake/lwip.cmake)

    # The port sources build into the firmware, not into lwip: they reach
    # the board through board.h, which lives in the platform's directory.
    target_sources(${tgt} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/net/net.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_ether.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_dhcpd.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_switch.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_telnet.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_tftp.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_gdb.c"
        "${CMAKE_SOURCE_DIR}/src/net/net_pins.c")
    if(NOT EMU_NET_ETHER)
        target_sources(${tgt} PRIVATE "${CMAKE_SOURCE_DIR}/src/net/net_sio.c")
    endif()

    # emu_gdb.c and the frontends' register maps are already in emucore,
    # which this links: naming them again compiled a second copy and tied
    # the network build to RV32, so a G4MH firmware served the wrong `g`
    # packet layout.
    #
    # Linking lwip PUBLIC-exports src/net (for lwipopts.h and arch/cc.h)
    # and lwIP's own headers onto the firmware, and carries
    # EMU_NET_LINK_PPP so the stack and the firmware cannot disagree about
    # the framing.
    target_link_libraries(${tgt} PRIVATE lwip)

    target_compile_definitions(${tgt} PRIVATE
        EMU_NET=1
        EMU_NET_ADDR="${EMU_NET_ADDR}"
        EMU_NET_PEER="${EMU_NET_PEER}"
        EMU_NET_MASK="${EMU_NET_MASK}"
        EMU_PINS_PORT=${EMU_PINS_PORT})
endfunction()
