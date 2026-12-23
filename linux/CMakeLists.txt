# Platy APRS for the M5Stack CardputerZero (Linux, aarch64): the firmware from
# ../src built as two apps, see docs/CARDPUTER_ZERO.md and linux/build.sh.
#   platy-aprs      the LVGL UI on the 320x170 LCD, started from APPLaunch;
#   platy-aprs-gtk  a GTK 3 window for the desktop, any size.
cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0169)
  cmake_policy(SET CMP0169 OLD)  # FetchContent_Populate: sources only
endif()
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
project(platy-czero CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Same versions platformio.ini pins for the ESP32 builds.
# Unused code and data (LovyanGFX's built-in CJK fonts, most of all) are
# dropped at link time.
add_compile_options(-ffunction-sections -fdata-sections)
add_link_options(-Wl,--gc-sections)

include(FetchContent)
FetchContent_Declare(radiolib URL https://github.com/jgromes/RadioLib/archive/refs/tags/7.7.1.tar.gz)
FetchContent_Declare(lvgl URL https://github.com/lvgl/lvgl/archive/refs/tags/v9.6.0.tar.gz)
FetchContent_Declare(lovyangfx URL https://github.com/lovyan03/LovyanGFX/archive/refs/tags/1.2.34.tar.gz)
FetchContent_Declare(arduinojson URL https://github.com/bblanchon/ArduinoJson/archive/refs/tags/v7.4.2.tar.gz)
# TinyGPSPlus 1.1.0 (upstream has no tag for it).
FetchContent_Declare(tinygps
  URL https://github.com/mikalhart/TinyGPSPlus/archive/c093432911f5e1a2f54844976d3a14ec212f2403.tar.gz)
foreach(dep radiolib lvgl lovyangfx arduinojson tinygps)
  FetchContent_GetProperties(${dep})
  if(NOT ${dep}_POPULATED)
    FetchContent_Populate(${dep})
  endif()
endforeach()

set(FW ${CMAKE_CURRENT_SOURCE_DIR}/../src)
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION APP_VERSION LIMIT_COUNT 1)

file(GLOB RADIOLIB_SRC
  ${radiolib_SOURCE_DIR}/src/*.cpp
  ${radiolib_SOURCE_DIR}/src/utils/*.cpp
  ${radiolib_SOURCE_DIR}/src/protocols/PhysicalLayer/*.cpp
  ${radiolib_SOURCE_DIR}/src/modules/SX126x/*.cpp)
add_library(radiolib STATIC ${RADIOLIB_SRC})
target_include_directories(radiolib PUBLIC ${radiolib_SOURCE_DIR}/src)

foreach(lib mbedtls mbedx509 mbedcrypto)
  string(TOUPPER ${lib} var)
  find_library(${var}_STATIC NAMES lib${lib}.a)
  if(${var}_STATIC)
    set(${var} ${${var}_STATIC})
  else()
    find_library(${var} NAMES ${lib} REQUIRED)
  endif()
endforeach()
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk+-3.0)

# String/Print/Stream from the arduino-esp32 core (2.0.17), so they behave as
# on the ESP32 builds.
set(ACORE_DIR ${CMAKE_BINARY_DIR}/arduino-core)
set(ACORE_URL https://raw.githubusercontent.com/espressif/arduino-esp32/2.0.17/cores/esp32)
foreach(f WString.h WString.cpp Print.h Print.cpp Printable.h Stream.h Stream.cpp
          StreamString.h StreamString.cpp stdlib_noniso.h stdlib_noniso.c WCharacter.h)
  if(NOT EXISTS ${ACORE_DIR}/${f})
    file(DOWNLOAD ${ACORE_URL}/${f} ${ACORE_DIR}/${f} STATUS st)
    list(GET st 0 rc)
    if(NOT rc EQUAL 0)
      file(REMOVE ${ACORE_DIR}/${f})
      message(FATAL_ERROR "download ${f}: ${st}")
    endif()
  endif()
endforeach()
set(ACORE_SRC ${ACORE_DIR}/WString.cpp ${ACORE_DIR}/Print.cpp ${ACORE_DIR}/Stream.cpp
  ${ACORE_DIR}/StreamString.cpp ${ACORE_DIR}/stdlib_noniso.c)

# LVGL with the firmware's include/lv_conf.h.
file(GLOB_RECURSE LVGL_SRC ${lvgl_SOURCE_DIR}/src/*.c)
add_library(lvgl STATIC ${LVGL_SRC})
target_include_directories(lvgl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../include ${lvgl_SOURCE_DIR})
target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE=1 DEVICE_CARDPUTER_ZERO=1)

file(GLOB_RECURSE LGFX_SRC
  ${lovyangfx_SOURCE_DIR}/src/lgfx/v1/*.cpp ${lovyangfx_SOURCE_DIR}/src/lgfx/v1/*.c
  ${lovyangfx_SOURCE_DIR}/src/lgfx/utility/*.c ${lovyangfx_SOURCE_DIR}/src/lgfx/Fonts/efont/*.c
  ${lovyangfx_SOURCE_DIR}/src/lgfx/Fonts/IPA/*.c)
list(FILTER LGFX_SRC EXCLUDE REGEX "/platforms/(esp|rp2040|samd|stm32|spresense|arduino|sdl|opencv)")
add_library(lgfx_fb STATIC ${LGFX_SRC})
target_include_directories(lgfx_fb PUBLIC ${lovyangfx_SOURCE_DIR}/src)
target_compile_definitions(lgfx_fb PUBLIC LGFX_LINUX_FB=1)

# ── Firmware sources ──────────────────────────────────────────────────────────
# Services, protocol and storage: shared by both apps.
set(PLATY_CORE_SRC
  aprs/aprs_encoder.cpp aprs/aprs_parser.cpp aprs/gating.cpp aprs/lora_frame.cpp
  aprs/passcode.cpp aprs/smart_beacon.cpp ax25/ax25.cpp kiss/kiss.cpp
  config/config.cpp hal/board.cpp hal/gps.cpp
  net/aprs_is.cpp net/web_server.cpp
  services/alerts.cpp services/backup.cpp services/beacon.cpp services/data_store.cpp
  services/favorites.cpp services/messages.cpp services/notify_led.cpp services/router.cpp
  services/sd_log.cpp transport/kiss_host.cpp transport/lora_aprs.cpp util/geo.cpp util/lora_power.cpp
  util/spell.cpp ui/spell_en.cpp)
list(TRANSFORM PLATY_CORE_SRC PREPEND ${FW}/)
# The spell check word list, generated from dict/ by tools/gen_spell_dict.py
# (a PlatformIO pre: script; linux/build.sh runs it on the host).
if(NOT EXISTS ${FW}/ui/spell_dict_en.h)
  message(FATAL_ERROR "src/ui/spell_dict_en.h is missing: run python3 tools/gen_spell_dict.py")
endif()
# The LVGL UI and the hardware only the LCD app drives.
set(PLATY_LCD_SRC
  main.cpp hal/display.cpp hal/keyboard.cpp hal/screen.cpp
  ui/ui.cpp ui/map_view.cpp ui/font_star_14.c ui/splash_img.c ui/splash_img_large.c
  ui/splash_img_mono.c ui/splash_img_mono_small.c)
list(TRANSFORM PLATY_LCD_SRC PREPEND ${FW}/)
# Linux stand-ins for the ESP32-only parts (Wi-Fi, BLE, SD, audio, OTA) and the
# host KISS link.
file(GLOB PLATY_LINUX_SRC platy/*.cpp)
set(SHIM_SRC
  app/arduino_app.cpp app/czero_process.cpp app/esp_linux.cpp app/freertos_linux.cpp
  app/fs_linux.cpp app/http_client_linux.cpp app/net_linux.cpp app/nvs_linux.cpp
  app/preferences_linux.cpp app/serial_tty.cpp app/system_linux.cpp app/web_server_linux.cpp
  app/wire_linux.cpp hal/linux_hal.cpp hal/linux_board.cpp)

set(PLATY_INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/app/shim ${ACORE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/app ${CMAKE_CURRENT_SOURCE_DIR}/hal ${FW} ${FW}/hal ${tinygps_SOURCE_DIR}/src ${arduinojson_SOURCE_DIR}/src)
# ArduinoJson only recognises String/Stream/Print when ARDUINO is set, which
# would also switch RadioLib and LovyanGFX to their Arduino backends.
set(PLATY_DEFS DEVICE_CARDPUTER_ZERO=1 APP_VERSION="${APP_VERSION}" RADIOLIB_EXCLUDE_APRS=1
  ARDUINOJSON_ENABLE_ARDUINO_STRING=1 ARDUINOJSON_ENABLE_ARDUINO_STREAM=1 ARDUINOJSON_ENABLE_ARDUINO_PRINT=1)

# The services as one object library, built once for both apps.
add_library(platy_core OBJECT ${PLATY_CORE_SRC} ${PLATY_LINUX_SRC} ${SHIM_SRC} ${ACORE_SRC}
  ${tinygps_SOURCE_DIR}/src/TinyGPS++.cpp)
# TinyGPS++ brings its own millis() unless ARDUINO is set; the shim has one.
set_source_files_properties(${tinygps_SOURCE_DIR}/src/TinyGPS++.cpp
  TARGET_DIRECTORY platy_core PROPERTIES COMPILE_DEFINITIONS ARDUINO=10819)
target_include_directories(platy_core PRIVATE ${PLATY_INCLUDES})
target_compile_definitions(platy_core PRIVATE ${PLATY_DEFS})
target_compile_options(platy_core PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
target_link_libraries(platy_core PRIVATE lvgl lgfx_fb radiolib PkgConfig::GIO)

add_executable(platy-aprs ${PLATY_LCD_SRC} app/main_linux.cpp app/keys_linux.cpp ui/keyboard.cpp)
target_include_directories(platy-aprs PRIVATE ${PLATY_INCLUDES})
target_compile_definitions(platy-aprs PRIVATE ${PLATY_DEFS})
target_compile_options(platy-aprs PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
target_link_libraries(platy-aprs PRIVATE platy_core lvgl lgfx_fb radiolib PkgConfig::GIO
  ${MBEDTLS} ${MBEDX509} ${MBEDCRYPTO} Threads::Threads m)

# The desktop app: the same services, with GTK 3 pages in place of the LVGL UI.
file(GLOB GTK_SRC CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/gtk/*.cpp)
add_executable(platy-aprs-gtk ${GTK_SRC})
target_include_directories(platy-aprs-gtk PRIVATE ${PLATY_INCLUDES} ${CMAKE_CURRENT_SOURCE_DIR}/gtk)
target_compile_definitions(platy-aprs-gtk PRIVATE ${PLATY_DEFS} PLATY_GTK=1)
target_compile_options(platy-aprs-gtk PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
target_link_libraries(platy-aprs-gtk PRIVATE platy_core lvgl lgfx_fb radiolib PkgConfig::GTK PkgConfig::GIO
  ${MBEDTLS} ${MBEDX509} ${MBEDCRYPTO} Threads::Threads m)

# ── Package ───────────────────────────────────────────────────────────────────
# The .deb (linux/build.sh --deb): installs under /usr/share/APPLaunch for the
# launcher and the CardputerZero App Store (linux/packaging/app-builder.json).
string(REGEX REPLACE "^v" "" APP_DEB_VERSION "${APP_VERSION}")
set(ICON share/images/platy-aprs.png)   # relative to /usr/share/APPLaunch, as the stock entries
configure_file(install/platy-aprs.desktop ${CMAKE_CURRENT_BINARY_DIR}/platy-aprs.desktop @ONLY)
install(TARGETS platy-aprs RUNTIME DESTINATION share/APPLaunch/bin)
if(TARGET platy-aprs-gtk)
  install(TARGETS platy-aprs-gtk RUNTIME DESTINATION share/APPLaunch/bin)
endif()
install(PROGRAMS install/platy-aprs-launch DESTINATION share/APPLaunch/bin)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/platy-aprs.desktop DESTINATION share/APPLaunch/applications)
install(FILES install/platy-aprs.png DESTINATION share/APPLaunch/share/images)
# The desktop menu entry, its icon and a Radio submenu for it. The store
# allows no files in usr/share/applications or /etc, so the app copies them
# into ~/.local/share and ~/.config/menus at each start (app/czero_process.cpp).
install(FILES install/platy-aprs-desktop.desktop DESTINATION share/platy-aprs RENAME platy-aprs.desktop)
install(FILES install/platy-aprs-radio.menu install/platy-aprs-radio.directory DESTINATION share/platy-aprs)
install(FILES install/platy-aprs.png DESTINATION share/platy-aprs)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE DESTINATION share/doc/platy-aprs RENAME copyright)
set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME platy-aprs)
set(CPACK_PACKAGE_VERSION "${APP_DEB_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "platy-aprs-cardputer-zero-${APP_VERSION}_arm64")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_PACKAGE_CONTACT "oumike <michael.cojocari@gmail.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Platy APRS: APRS messaging over LoRa, a KISS TNC or APRS-IS")
set(CPACK_DEBIAN_PACKAGE_DESCRIPTION
  "APRS messages, stations, monitor, beacons, iGate and digipeater for the M5Stack\n CardputerZero: the Cap LoRa-1262 (LoRa APRS), a Bluetooth, TCP (Direwolf) or\n serial KISS TNC, and APRS-IS.")
set(CPACK_DEBIAN_PACKAGE_SECTION APPLaunch)
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE arm64)
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/oumike/platy-aprs")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "network-manager, bluez, adwaita-icon-theme, librsvg2-common")
set(CPACK_STRIP_FILES ON)
include(CPack)
