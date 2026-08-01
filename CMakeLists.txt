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
    mic.c
    usb_audio.c
    trace.c
    spk.c
)

# I2S receiver program for the ICS-43434 -> generates i2s_duplex.pio.h
pico_generate_pio_header(benco_phone ${CMAKE_CURRENT_LIST_DIR}/i2s_duplex.pio)

# tusb_config.h + descriptors live in this dir
target_include_directories(benco_phone PRIVATE ${CMAKE_CURRENT_LIST_DIR})

# The SDK's default main stack is 2 KB, and USB control transfers nest deeply
# (usbd -> audiod_set_interface -> our class callbacks). 4 KB fills SCRATCH_X
# exactly and leaves real headroom. Do not drop this back to the default.
target_compile_definitions(benco_phone PRIVATE PICO_STACK_SIZE=0x1000
                           PICO_PANIC_FUNCTION=benco_panic)

target_link_libraries(benco_phone
    pico_stdlib
    hardware_watchdog
    hardware_pio
    hardware_dma
    hardware_clocks
    tinyusb_device
    tinyusb_board
)

# We talk to TinyUSB directly, so DON'T route stdio over USB.
pico_enable_stdio_usb(benco_phone 0)
pico_enable_stdio_uart(benco_phone 0)

pico_add_extra_outputs(benco_phone)   # -> benco_phone.uf2

# ---- No-audio bisect build --------------------------------------------------
# Same firmware with the UAC2 mic compiled out, for isolating USB problems.
# -> benco_phone_noaudio.uf2
add_executable(benco_phone_noaudio
    main.c
    usb_descriptors.c
    ringer.c
    dial.c
    mic.c
    usb_audio.c
    trace.c
    spk.c
)
pico_generate_pio_header(benco_phone_noaudio ${CMAKE_CURRENT_LIST_DIR}/i2s_duplex.pio)
target_compile_definitions(benco_phone_noaudio PRIVATE BENCO_USB_AUDIO=0 PICO_STACK_SIZE=0x1000
                           PICO_PANIC_FUNCTION=benco_panic)
target_include_directories(benco_phone_noaudio PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(benco_phone_noaudio
    pico_stdlib hardware_watchdog hardware_pio hardware_dma hardware_clocks
    tinyusb_device tinyusb_board
)
pico_enable_stdio_usb(benco_phone_noaudio 0)
pico_enable_stdio_uart(benco_phone_noaudio 0)
pico_add_extra_outputs(benco_phone_noaudio)
