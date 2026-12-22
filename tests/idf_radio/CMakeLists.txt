# Radio acceptance test: one board transmits beacons on a cycle of
# channels, a second board with stock firmware counts them.
#
#   -D ROLE=tx|rx|ofdm            which firmware to build
#   -D WITH_CEDARPHY=ON      link cedarphy beside the original PHY library
#   -D CEDARPHY_STANDALONE=ON  link cedarphy instead of the original PHY library
#   -D CEDARMAC_DIR=<path>   use CedarMAC from that checkout instead of the stock Wi-Fi library
cmake_minimum_required(VERSION 3.22)
set(ROLE "tx" CACHE STRING "Radio test source in main/ (tx, rx, ofdm, etc.)")
option(WITH_CEDARPHY "Link cedarphy (hybrid)" OFF)
option(CEDARPHY_STANDALONE "Link cedarphy instead of the original PHY library" OFF)
set(CEDARMAC_DIR "" CACHE PATH "CedarMAC checkout")
if(WITH_CEDARPHY)
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../idf")
endif()
if(CEDARPHY_STANDALONE)
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../idf/cedarphy_standalone")
endif()
if(CEDARMAC_DIR)
    list(APPEND EXTRA_COMPONENT_DIRS "${CEDARMAC_DIR}/components")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(cedarphy_radio_test)
