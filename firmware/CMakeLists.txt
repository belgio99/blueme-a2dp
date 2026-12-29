# cmake -B build -DPICO_SDK_PATH=<pico-sdk 2.3.1> && cmake --build build
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pico_w CACHE STRING "pico_w")
set(PICO_USE_FASTEST_SUPPORTED_CLOCK 1)
include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(blueme-a2dp C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_BUILD_TYPE Release)
pico_sdk_init()
file(READ VERSION VERSION)
string(STRIP "${VERSION}" VERSION)

set(COMMON src/main.c src/iap.c src/usb.c src/iso.c src/soft.c src/softwire.c src/flashsafe.c src/bridge.c src/disk.c src/log.c src/button.c)
if(PICO_BOARD STREQUAL pico_w)
	add_executable(blueme ${COMMON} src/board_w.c src/program_blueme.c src/audio.c src/bt.c)
	if(IPOD_AT_ONCE) # only for tests at the computer: do not wait for the phone to play
		target_compile_definitions(blueme PRIVATE IPOD_AT_ONCE=${IPOD_AT_ONCE})
	endif()
	set(PROGRAMS blueme)
	set(RADIO pico_cyw43_arch_none pico_btstack_cyw43 pico_btstack_classic pico_btstack_sbc_decoder)
else()
	# For the emulator, which has no radio: with a tone instead of a phone, the same with a phone that comes
	# and goes, and the iPod alone
	set(TONE src/board_plain.c src/program_tone.c src/tone.c)
	add_executable(emu-blueme ${COMMON} ${TONE})
	add_executable(emu-phone ${COMMON} ${TONE})
	target_compile_definitions(emu-phone PRIVATE FAKE_PHONE)
	set(ALONE ${COMMON})
	list(REMOVE_ITEM ALONE src/soft.c src/softwire.c)
	add_executable(emu-ipod ${ALONE} ${TONE})
	target_compile_definitions(emu-ipod PRIVATE IPOD_ONLY=1)
	set(PROGRAMS emu-blueme emu-phone emu-ipod)
endif()
foreach(t ${PROGRAMS})
	target_include_directories(${t} PRIVATE src)
	target_compile_options(${t} PRIVATE -Wall -Wextra -Wno-unused-parameter)
	target_compile_definitions(${t} PRIVATE
		VERSION="${t} ${VERSION}"
		PICO_STACK_SIZE=0x1000
		PICO_PANIC_FUNCTION=app_panic
		PICO_FLASH_ASSERT_ON_UNSAFE=0
		CYW43_LWIP=0
		PICO_RP2040_USB_DEVICE_ENUMERATION_FIX=1
		PICO_MAX_SHARED_IRQ_HANDLERS=8)
	target_link_libraries(${t} PRIVATE
		pico_stdlib pico_multicore pico_flash pico_unique_id hardware_flash hardware_watchdog hardware_exception hardware_dma hardware_pio
		tinyusb_device ${RADIO})
	target_link_options(${t} PRIVATE -Wl,--wrap=hw_endpoint_xfer_continue -Wl,--wrap=dcd_edpt_xfer)
	pico_enable_stdio_uart(${t} 0)
	pico_enable_stdio_usb(${t} 0)
	pico_set_program_name(${t} "${t}")
	pico_set_program_version(${t} "${VERSION}")
	pico_add_extra_outputs(${t})
endforeach()
