idf_component_register(
    SRCS "main.cpp" "switcher.cpp" "switcher_draw.cpp" "system_settings.cpp" "tamago_figures.cpp" "tamago_lcd.c" "module_loader.c" "board.c" "audio_cue.c" "lcd_scale.c" "page_index.c" "ble_ir.c" "ble_secure.c" "fast_memory.c"
         "../../runtime/device.c" "../../runtime/session.c" "../../runtime/pcm.c" "../../runtime/flash_seed.c"
         "../../runtime/native_wait.c" "phone_setup.cpp" "phone_games.cpp"
         "../../third_party/es8311/es8311.c" "../../third_party/qrcodegen/qrcodegen.c"
    INCLUDE_DIRS "." "../../include" "../../third_party/paramix/core" "../../third_party/es8311" "../../third_party/qrcodegen"
    EMBED_FILES "settings_icon.bin" "gift.bin" "menu_han.bin" "title_font.bin" "phone.html"
    REQUIRES bt elf_loader esp_lcd esp_timer esp_pm esp_adc esp_wifi esp_netif esp_event esp_http_server lwip esp_driver_gpio esp_driver_spi esp_driver_i2s esp_driver_ledc
             esp_driver_usb_serial_jtag driver fatfs sdmmc json nvs_flash mbedtls esp_psram
             spi_flash esp_app_format esp_hw_support)
get_filename_component(tamapi_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-attributes -Wno-unused-function "-fmacro-prefix-map=${tamapi_root}=.")
file(SIZE "${CMAKE_CURRENT_LIST_DIR}/settings_icon.bin" settings_icon_bytes)
if(NOT settings_icon_bytes EQUAL 32768)
    message(FATAL_ERROR "Regenerate the 128x128 RGB565 bitmap with tools/make-settings-icon.cpp")
endif()
set(retired_list "${CMAKE_CURRENT_SOURCE_DIR}/../../include/retired_roms.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${retired_list}")
file(STRINGS "${retired_list}" retired_ids)
list(TRANSFORM retired_ids PREPEND "\"")
list(TRANSFORM retired_ids APPEND "\",\n")
string(JOIN "" retired_literals ${retired_ids})
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/retired_roms.inc" CONTENT "${retired_literals}")
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_source_files_properties(board.c lcd_scale.c tamago_lcd.c switcher_draw.cpp switcher.cpp PROPERTIES COMPILE_OPTIONS "-O2")
