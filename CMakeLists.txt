# Builds the recompiled game: for the console with -DCMAKE_TOOLCHAIN_FILE=<xsdk>/cmake/xsdk.cmake, else for this PC.
cmake_minimum_required(VERSION 3.25)
project(mhtri360 C)

set(GEN "${CMAKE_SOURCE_DIR}/build/gen" CACHE PATH "Where recomp.py wrote the game's C")
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O2" CACHE STRING "" FORCE)

file(GLOB GAME CONFIGURE_DEPENDS "${GEN}/*.c")
if(NOT GAME)
	message(FATAL_ERROR "no generated code in ${GEN}: run recomp/recomp.py first")
endif()
add_executable(mhtri360 ${GAME} runtime/main.c runtime/rt_core.c runtime/rt_hw.c runtime/rt_ios.c runtime/rt_os.c
	runtime/rt_pad.c runtime/rt_audio.c runtime/ax_mix.c runtime/gx_fifo.c runtime/gx_shader.c runtime/gx_texture.c)
target_include_directories(mhtri360 PRIVATE runtime "${GEN}")
set_target_properties(mhtri360 PROPERTIES C_STANDARD 17 C_EXTENSIONS ON)
# The guest's arithmetic is written out as it was: no fusing of what the game kept apart
target_compile_options(mhtri360 PRIVATE -ffp-contract=off -Wall -Wno-unused-label)
if(XSDK)
	get_filename_component(XSDK_SOURCE "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
	set(XSDK_SOURCE "${XSDK_SOURCE}/../src")
	target_sources(mhtri360 PRIVATE runtime/gpu_xenos.c)
	target_compile_definitions(mhtri360 PRIVATE MHTRI360_XENON) # the toolchain has no macro of its own for the console
	target_include_directories(mhtri360 PRIVATE "${CMAKE_CURRENT_LIST_DIR}/runtime" "${XSDK_SOURCE}") # gpu_private.h: the kernel's swap
	xsdk_add_xex(mhtri360 NAME "mhtri360")
else()
	find_package(Threads REQUIRED)
	target_link_libraries(mhtri360 PRIVATE Threads::Threads m)
	find_library(EGL_LIB EGL)
	find_library(GL_LIB GL)
	if(EGL_LIB AND GL_LIB)
		target_sources(mhtri360 PRIVATE runtime/gpu_gl.c)
		target_link_libraries(mhtri360 PRIVATE ${EGL_LIB} ${GL_LIB})
	else()
		target_sources(mhtri360 PRIVATE runtime/gpu_none.c)
	endif()
endif()
