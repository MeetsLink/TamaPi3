cmake_minimum_required(VERSION 3.18)
project(tamago_clean LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(tg STATIC
    implementation/cpu.c
    implementation/machine.c
    implementation/clock.c
    implementation/serial.c
    implementation/snapshot.c)
target_include_directories(tg PUBLIC interface)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    include(CTest)
    if(BUILD_TESTING)
        add_executable(tg_synthetic verification/synthetic.c)
        target_link_libraries(tg_synthetic PRIVATE tg)
        add_test(NAME synthetic COMMAND tg_synthetic)
        add_executable(tg_probes verification/probes.c)
        target_link_libraries(tg_probes PRIVATE tg)
        add_test(NAME peripherals COMMAND tg_probes)
    endif()
endif()
