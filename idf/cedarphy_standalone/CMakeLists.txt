# ESP-IDF component: cedarphy in place of the original PHY library.
#
# Use: put this directory (the directory itself, not its parent, which
# also holds the hybrid component) in EXTRA_COMPONENT_DIRS and make a
# component of the application require "cedarphy_standalone". No file
# of ESP-IDF is changed.
#
# What it does, see spec/standalone.md section 5:
#  - builds the portable code (src/), the ESP32 hardware layer and the
#    layer that defines the PHY library's link names,
#  - takes the original library out of the link by pointing ESP-IDF's
#    imported target for it at an archive without members,
#  - maps its own archive in memory the way ESP-IDF maps the original
#    (linker.lf): all data in RAM, the wake-from-sleep code in RAM when
#    the firmware is configured for it. The code that must always be
#    in RAM gets there by its section names (src/cedar_place.h).
#
# The RTC support library (librtc.a) stays in the link.

set(cedar_root "${CMAKE_CURRENT_LIST_DIR}/../..")
file(GLOB cedar_portable "${cedar_root}/src/*.c")

idf_component_register(
    SRCS ${cedar_portable}
         "${cedar_root}/target/esp32/cedar_hal_esp32.c"
         "${cedar_root}/target/esp32/cedar_link_esp32.c"
    INCLUDE_DIRS "${cedar_root}/src"
    PRIV_REQUIRES esp_phy
    LDFRAGMENTS linker.lf)

# CEDAR_STANDALONE: the hardware layer leaves the table install and
# the table pointer to the link layer. CEDAR_PLACE_SECTIONS: the
# placement words of src/cedar_place.h name sections.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CEDAR_STANDALONE=1 CEDAR_PLACE_SECTIONS=1)

if(NOT CONFIG_IDF_TARGET_ESP32)
    message(FATAL_ERROR "cedarphy_standalone: only the classic ESP32 is supported")
endif()
if(CONFIG_ESP_PHY_ENABLE_CERT_TEST)
    message(FATAL_ERROR "cedarphy_standalone: CONFIG_ESP_PHY_ENABLE_CERT_TEST links the RF "
                        "test libraries, which need functions and variables of the "
                        "original PHY library that cedarphy does not have")
endif()
if(CONFIG_BT_ENABLED)
    message(FATAL_ERROR "cedarphy_standalone: Bluetooth (CONFIG_BT_ENABLED) is not supported; "
                        "the controller needs PHY functions that cedarphy does not define")
endif()
if(NOT TARGET esp_phy_libphy)
    message(FATAL_ERROR "cedarphy_standalone: ESP-IDF's target for the PHY library "
                        "(esp_phy_libphy) does not exist; is CONFIG_APP_NO_BLOBS set?")
endif()

# The hybrid component substitutes its own copy of the original for the
# same target; the two cannot be in one build.
idf_build_get_property(cedar_build_components BUILD_COMPONENTS)
if("cedarphy" IN_LIST cedar_build_components)
    message(FATAL_ERROR "cedarphy_standalone: the hybrid component \"cedarphy\" is in this "
                        "build too; use one of the two")
endif()

# An archive with no members under the original's file name. ESP-IDF's
# target and everything that depends on it stay as they are; the
# linker finds nothing in it.
set(cedar_none_lib "${CMAKE_CURRENT_BINARY_DIR}/none/libphy.a")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/none")
file(WRITE "${cedar_none_lib}" "!<arch>\n")
set_property(TARGET esp_phy_libphy PROPERTY IMPORTED_LOCATION "${cedar_none_lib}")

# The link names are called from archives that can come later on the
# link line than ours; asking for a symbol of the object that defines
# them takes it into the link whatever the order.
target_link_options(${COMPONENT_LIB} INTERFACE "SHELL:-u cedarphy_link_anchor")
