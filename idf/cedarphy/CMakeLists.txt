# ESP-IDF component: cedarphy beside the original PHY library (hybrid).
#
# Use: add this directory's parent to EXTRA_COMPONENT_DIRS and make a
# component of the application require "cedarphy".
#
# What it does, see spec/hybrid_link.md:
#  - builds the portable code (src/) and the ESP32 target layer,
#  - redirects the entry points taken over with the linker's --wrap,
#  - links a build-time copy of the original library in which one
#    file-local variable is made visible to the linker, because the
#    state exchange of spec/state.md needs its address. The original
#    file in the ESP-IDF tree is not touched.

set(cedar_root "${CMAKE_CURRENT_LIST_DIR}/../..")
file(GLOB cedar_portable "${cedar_root}/src/*.c")

idf_component_register(
    SRCS ${cedar_portable}
         "${cedar_root}/target/esp32/cedar_hal_esp32.c"
         "${cedar_root}/target/esp32/cedar_wrap_esp32.c"
         "cedar_shim_esp32.c"
    INCLUDE_DIRS "${cedar_root}/src"
    PRIV_INCLUDE_DIRS "${cedar_root}/target/esp32"
    PRIV_REQUIRES esp_phy)

# CEDARPHY_ORIG_CALS: calibrations to leave to the original library, as
# a list of the switch names of src/cedar_hooks.h without their prefix,
# for example -DCEDARPHY_ORIG_CALS="RC_FILTER;TX_POWER". For finding out
# which calibration a difference on the chip comes from.
set(CEDARPHY_ORIG_CALS "" CACHE STRING "Calibrations routed to the original (CEDAR_USE_HOOK_ suffixes)")
foreach(cal ${CEDARPHY_ORIG_CALS})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "CEDAR_USE_HOOK_${cal}=1")
endforeach()

if(NOT CONFIG_IDF_TARGET_ESP32)
    message(FATAL_ERROR "cedarphy: only the classic ESP32 is supported so far")
endif()
if(NOT TARGET esp_phy_libphy)
    message(FATAL_ERROR "cedarphy: the hybrid build needs the original PHY library (esp_phy)")
endif()

# The state layout is that of one exact library build.
get_target_property(cedar_orig_lib esp_phy_libphy IMPORTED_LOCATION)
file(SHA256 "${cedar_orig_lib}" cedar_orig_sha)
file(STRINGS "${cedar_root}/ref/esp32/libphy.a.sha256" cedar_pin LIMIT_COUNT 1)
string(REGEX MATCH "^[0-9a-f]+" cedar_pin "${cedar_pin}")
if(NOT cedar_orig_sha STREQUAL cedar_pin)
    message(FATAL_ERROR "cedarphy: ${cedar_orig_lib} is not the library build "
                        "the hybrid state layout was written for (ref/esp32/libphy.a.sha256)")
endif()

# Entry points taken over: one CEDAR_WRAP(name) line each in the list file.
file(STRINGS "${cedar_root}/target/esp32/cedar_wrap_list.h" cedar_wrap_lines REGEX "^CEDAR_WRAP\\(")
if(NOT cedar_wrap_lines)
    message(FATAL_ERROR "cedarphy: no entries found in cedar_wrap_list.h")
endif()
# CEDARPHY_PASSTHROUGH=ON links everything but redirects nothing: the
# original runs alone, with the shim available to test code that wants
# to look at its state. For A/B measurements.
option(CEDARPHY_PASSTHROUGH "Link cedarphy without taking over any entry point" OFF)
if(CEDARPHY_PASSTHROUGH)
    set(cedar_wrap_lines "")
endif()
foreach(line ${cedar_wrap_lines})
    string(REGEX REPLACE "^CEDAR_WRAP\\(([A-Za-z0-9_]+)\\).*" "\\1" name "${line}")
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${name}")
    # The callers are in libraries that come later on the link line.
    target_link_options(${COMPONENT_LIB} INTERFACE "SHELL:-u __wrap_${name}")
endforeach()

# Copy of the original with the one file-local state variable made
# global. The file keeps its name: linker fragments refer to it.
set(cedar_hybrid_lib "${CMAKE_CURRENT_BINARY_DIR}/hybrid/libphy.a")
add_custom_command(
    OUTPUT "${cedar_hybrid_lib}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/hybrid"
    COMMAND ${CMAKE_OBJCOPY} --globalize-symbol=rfbb_gain_swp
            "${cedar_orig_lib}" "${cedar_hybrid_lib}"
    DEPENDS "${cedar_orig_lib}"
    VERBATIM)
add_custom_target(cedarphy_hybrid_lib DEPENDS "${cedar_hybrid_lib}")
set_property(TARGET esp_phy_libphy PROPERTY IMPORTED_LOCATION "${cedar_hybrid_lib}")
add_dependencies(esp_phy_libphy cedarphy_hybrid_lib)
add_dependencies(${COMPONENT_LIB} cedarphy_hybrid_lib)
