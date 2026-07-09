cmake_minimum_required(VERSION 3.13)

# Pull in the Pico SDK (set PICO_SDK_PATH or drop pico_sdk_import.cmake here).
include(pico_sdk_import.cmake)

project(benco_phone C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(benco_phone
    main.c
    usb_descriptors.c
    ringer.c
    dial.c
)

# tusb_config.h + descriptors live in this dir
target_include_directories(benco_phone PRIVATE ${CMAKE_CURRENT_LIST_DIR})

target_link_libraries(benco_phone
    pico_stdlib
    hardware_pwm
    tinyusb_device
    tinyusb_board
)

# We talk to TinyUSB directly, so DON'T route stdio over USB.
pico_enable_stdio_usb(benco_phone 0)
pico_enable_stdio_uart(benco_phone 0)

pico_add_extra_outputs(benco_phone)   # -> benco_phone.uf2
