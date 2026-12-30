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
	runtime/rt_pad.c runtime/rt_audio.c runtime/ax_mix.c runtime/ax_reverb.c runtime/rt_math.c runtime/g3d.c runtime/rt_trap.c runtime/rt_watch.c runtime/thp.c runtime/game.c runtime/achieve.c runtime/gx_fifo.c runtime/gx_shader.c runtime/gx_texture.c runtime/gx_record.c runtime/gx_icon.c runtime/gpu_queue.c)
target_include_directories(mhtri360 PRIVATE runtime "${GEN}")
set(ICONS "" CACHE PATH "Where tools/icones.py wrote icones.h, if it did")
if(ICONS)
	set_source_files_properties(runtime/gx_icon.c PROPERTIES COMPILE_DEFINITIONS MHTRI360_ICONS INCLUDE_DIRECTORIES "${ICONS}")
endif()
# The achievements: the rules for the game, and what the console reads from the .xex
set(TITLE_ID 4D485452) # an ID of its own, "MHTR", as xsdk's titles share one
set(TITLE "Monster Hunter Tri")
set(AWARDS "${CMAKE_BINARY_DIR}/conquistas")
file(GLOB AWARDS_FROM CONFIGURE_DEPENDS conquistas/*)
add_custom_command(OUTPUT "${AWARDS}/conquistas.h" "${AWARDS}/conquistas.bin"
	COMMAND python3 "${CMAKE_SOURCE_DIR}/tools/conquistas.py" "${CMAKE_SOURCE_DIR}/conquistas" ${TITLE_ID} "${TITLE}" "${AWARDS}"
	DEPENDS ${AWARDS_FROM} tools/conquistas.py tools/icones.py VERBATIM)
target_sources(mhtri360 PRIVATE "${AWARDS}/conquistas.h")
set_source_files_properties(runtime/achieve.c PROPERTIES INCLUDE_DIRECTORIES "${AWARDS}"
	COMPILE_DEFINITIONS "ACHIEVE_DATABASE=\"${AWARDS}/conquistas.bin\"" OBJECT_DEPENDS "${AWARDS}/conquistas.h;${AWARDS}/conquistas.bin")
set_target_properties(mhtri360 PROPERTIES C_STANDARD 17 C_EXTENSIONS ON)
# The guest's arithmetic is written out as it was: no fusing of what the game kept apart
target_compile_options(mhtri360 PRIVATE -ffp-contract=off -Wall -Wno-unused-label)
set_source_files_properties(runtime/thp.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=fast;-Wno-psabi")
if(XSDK)
	get_filename_component(XSDK_SOURCE "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
	set(XSDK_SOURCE "${XSDK_SOURCE}/../src")
	target_sources(mhtri360 PRIVATE runtime/gpu_xenos.c runtime/gpu_cache.c)
	set_source_files_properties(runtime/gx_fifo.c runtime/rt_math.c runtime/g3d.c PROPERTIES COMPILE_OPTIONS "-O3;-Wno-psabi")
	set_source_files_properties(runtime/ax_reverb.c PROPERTIES COMPILE_OPTIONS "-O3;-ftree-vectorize") # off in xsdk's compiler
	target_compile_definitions(mhtri360 PRIVATE MHTRI360_XENON) # the toolchain has no macro of its own for the console
	target_include_directories(mhtri360 PRIVATE "${CMAKE_CURRENT_LIST_DIR}/runtime" "${XSDK_SOURCE}") # gpu_private.h: the kernel's swap
	# GCC looks for its assembler and its compiler proper in -B's folder first; named after what the assembler does to
	# the code, so that a change there builds everything again
	file(MD5 "${CMAKE_CURRENT_LIST_DIR}/tools/xenia_as.sh.in" AS_SUM)
	set(AS_DIR "${CMAKE_BINARY_DIR}/as-${AS_SUM}")
	execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-prog-name=as OUTPUT_VARIABLE REAL_AS OUTPUT_STRIP_TRAILING_WHITESPACE)
	configure_file(tools/xenia_as.sh.in "${AS_DIR}/as" @ONLY NEWLINE_STYLE UNIX FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
	execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-prog-name=cc1 OUTPUT_VARIABLE REAL_CC1 OUTPUT_STRIP_TRAILING_WHITESPACE)
	configure_file(tools/cc1.sh.in "${AS_DIR}/cc1" @ONLY NEWLINE_STYLE UNIX FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
	target_compile_options(mhtri360 PRIVATE "-B${AS_DIR}/")
	# As xsdk_add_xex does it, with the achievements' database for the title's name
	set_property(TARGET mhtri360 APPEND PROPERTY LINK_DEPENDS "${XSDK_ROOT}/build/libxsdk.a" "${XSDK_ROOT}/src/xsdk.ld" "${CMAKE_SOURCE_DIR}/tools/xex.py")
	add_custom_command(TARGET mhtri360 POST_BUILD
		COMMAND sh -c "'${CMAKE_OBJDUMP}' -d '$<TARGET_FILE:mhtri360>' | python3 '${XSDK_ROOT}/tools/xenia_scan.py'"
		COMMAND python3 "${CMAKE_SOURCE_DIR}/tools/xex.py" "${XSDK_ROOT}" "${AWARDS}/conquistas.bin" --title-id ${TITLE_ID} --title-name "${TITLE}"
			"$<TARGET_FILE:mhtri360>" "$<TARGET_FILE_DIR:mhtri360>/mhtri360.xex"
		VERBATIM)
else()
	if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
		set_source_files_properties(runtime/gx_fifo.c PROPERTIES COMPILE_OPTIONS "-mssse3;-Wno-psabi") # vectors' bytes moved at once
	endif()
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
