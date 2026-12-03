cmake_minimum_required(VERSION 3.16)
project(genicam VERSION 0.1.0 LANGUAGES C)

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(GC_BUILD_HOST "Build the camera controller SDK" ON)
option(GC_BUILD_CAMERA "Build the camera device SDK" ON)
option(GC_BUILD_DEMOS "Build the demos for the enabled roles" ON)
option(GC_BUILD_FWUPDATE "Build the optional GenICam firmware updater" OFF)
option(GC_BUILD_U3V_HOST "Build the USB3 Vision libusb Host transport" OFF)
option(GC_BUILD_U3V_CAMERA "Build the USB3 Vision Linux FunctionFS Camera transport" OFF)
option(GC_BUILD_GENTL "Build the optional GenTL Producer" OFF)
set(GC_GENTL_INCLUDE_DIR "" CACHE PATH "Directory containing EMVA GenTL 1.6 GenTL.h")
set(GC_GENTL_RUNTIME_NOTICE "" CACHE FILEPATH "Third-party notices for the GenTL runtime package")
set(GC_OSAL_SOURCE "" CACHE FILEPATH "Replacement for the built-in OSAL source")
set(GC_OSAL_LIBRARIES "" CACHE STRING "Libraries for the replacement OSAL source")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(gc_install_config "${CMAKE_INSTALL_LIBDIR}/cmake/genicam")
set(gc_objects "")
set(gc_dependencies "")
set(gc_platform_definitions "")
set(GC_FIND_THREADS FALSE)
set(GC_LIBUSB_CONFIG FALSE)
if(GC_OSAL_SOURCE)
	set(gc_osal_source "${GC_OSAL_SOURCE}")
	set(gc_platform_libraries ${GC_OSAL_LIBRARIES})
elseif(WIN32)
	set(gc_osal_source src/osal/osal.c)
	set(gc_platform_definitions _WIN32_WINNT=0x0600)
	set(gc_platform_libraries ws2_32 iphlpapi)
else()
	find_package(Threads REQUIRED)
	set(GC_FIND_THREADS TRUE)
	set(gc_osal_source src/osal/osal.c)
	set(gc_platform_definitions _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
	set(gc_platform_libraries Threads::Threads)
endif()

if(GC_BUILD_GENTL)
	list(APPEND gc_platform_definitions GC_OSAL_MODULE_PATH)
	if(NOT WIN32 AND NOT GC_OSAL_SOURCE)
		list(APPEND gc_platform_definitions _GNU_SOURCE)
		list(APPEND gc_platform_libraries ${CMAKE_DL_LIBS})
	endif()
endif()

function(gc_warnings target)
	if(MSVC)
		target_compile_options(${target} PRIVATE /W4)
	else()
		target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
	endif()
endfunction()

function(gc_install_target target component)
	install(TARGETS ${target} EXPORT genicam-${component}-targets
		ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT development)
	install(EXPORT genicam-${component}-targets NAMESPACE genicam::
		DESTINATION "${gc_install_config}" COMPONENT development)
endfunction()

function(gc_add_component component)
	cmake_parse_arguments(PART "" "" "SOURCES;DEPENDENCIES;PUBLIC" ${ARGN})
	add_library(genicam_${component}_objects OBJECT ${PART_SOURCES})
	target_include_directories(genicam_${component}_objects PRIVATE include src)
	target_compile_definitions(genicam_${component}_objects PRIVATE ${gc_platform_definitions})
	target_link_libraries(genicam_${component}_objects PRIVATE ${PART_DEPENDENCIES})
	gc_warnings(genicam_${component}_objects)

	set(objects "$<TARGET_OBJECTS:genicam_${component}_objects>")
	add_library(genicam_${component} STATIC ${objects})
	add_library(genicam::${component} ALIAS genicam_${component})
	set_target_properties(genicam_${component} PROPERTIES EXPORT_NAME ${component})
	target_include_directories(genicam_${component} PUBLIC
		"$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
		"$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
	target_link_libraries(genicam_${component}
		PUBLIC ${PART_PUBLIC} PRIVATE ${PART_DEPENDENCIES})
	gc_install_target(genicam_${component} ${component})

	set(gc_objects ${gc_objects} "${objects}" PARENT_SCOPE)
	set(gc_dependencies ${gc_dependencies} ${PART_DEPENDENCIES} PARENT_SCOPE)
endfunction()

gc_add_component(common
	SOURCES
		src/common/frame.c
		src/common/frame_queue.c
		src/common/log.c
		src/common/pfnc.c
		src/common/sfnc.c
		src/common/status.c
		src/gendc/container.c
		src/gendc/flow.c
		src/transport/gige/wire/gvcp.c
		src/transport/gige/wire/gvsp.c
		src/transport/gige/wire/gvsp_chunk.c
		"${gc_osal_source}"
	DEPENDENCIES ${gc_platform_libraries}
)

if(GC_BUILD_U3V_HOST)
	if(NOT GC_BUILD_HOST)
		message(FATAL_ERROR "GC_BUILD_U3V_HOST requires GC_BUILD_HOST")
	endif()
	find_package(libusb 1.0.22 CONFIG QUIET)
	if(TARGET libusb::usb-1.0)
		set(GC_LIBUSB_CONFIG TRUE)
		set(gc_libusb_target libusb::usb-1.0)
	else()
		find_package(PkgConfig REQUIRED)
		pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0>=1.0.22)
		set(gc_libusb_target PkgConfig::LIBUSB)
	endif()
endif()
if(GC_BUILD_U3V_HOST OR GC_BUILD_U3V_CAMERA)
	target_sources(genicam_common_objects PRIVATE
		src/transport/u3v/wire/u3vcp.c
		src/transport/u3v/wire/u3vsp.c)
endif()

if(GC_BUILD_U3V_CAMERA AND (NOT GC_BUILD_CAMERA OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"))
	message(FATAL_ERROR "GC_BUILD_U3V_CAMERA requires the Camera SDK and Linux FunctionFS")
endif()

if(GC_BUILD_HOST)
	find_package(EXPAT REQUIRED)
	find_package(ZLIB REQUIRED)
	set(gc_host_libraries EXPAT::EXPAT ZLIB::ZLIB)
	if(GC_BUILD_U3V_HOST)
		list(APPEND gc_host_libraries ${gc_libusb_target})
	endif()
	if(NOT WIN32 AND NOT GC_OSAL_SOURCE)
		list(APPEND gc_host_libraries m)
	endif()
	gc_add_component(host
		SOURCES
			src/host/device.c
			src/host/queue.c
		src/host/transport.c
			src/host/genapi/feature.c
			src/host/genapi/formula.c
			src/host/genapi/xml.c
			src/host/genapi/zip.c
			src/host/zip.c
			src/transport/gige/host/gvcp.c
			src/transport/gige/host/gvcp_event.c
			src/transport/gige/host/gvsp.c
			src/transport/gige/host/gvsp_chunk.c
			src/transport/gige/host/gvsp_gendc.c
			src/transport/gige/host/gvsp_multipart.c
		src/transport/gige/host/transport.c
		PUBLIC genicam_common
		DEPENDENCIES ${gc_host_libraries}
	)
endif()

if(GC_BUILD_U3V_HOST)
	target_sources(genicam_host_objects PRIVATE
		src/transport/u3v/host/transport.c
		src/transport/u3v/host/u3vcp.c
		src/transport/u3v/host/u3vsp.c
		src/transport/u3v/host/usb.c)
	target_compile_definitions(genicam_host_objects PRIVATE GC_BUILD_U3V_HOST)
endif()

if(GC_BUILD_FWUPDATE)
	if(NOT GC_BUILD_HOST)
		message(FATAL_ERROR "GC_BUILD_FWUPDATE requires GC_BUILD_HOST")
	endif()
	include(cmake/genicam-pcre2.cmake)
	if(NOT TARGET PCRE2::8BIT)
		message(FATAL_ERROR "GC_BUILD_FWUPDATE requires the PCRE2 8-bit library")
	endif()
	gc_add_component(fwupdate
		SOURCES
			src/host/fwupdate/file.c
			src/host/fwupdate/package.c
			src/host/fwupdate/update.c
			src/host/fwupdate/xml.c
		PUBLIC genicam_host
		DEPENDENCIES EXPAT::EXPAT PCRE2::8BIT
	)
endif()

if(GC_BUILD_CAMERA)
	gc_add_component(camera
		SOURCES
			src/camera/camera.c
			src/transport/gige/camera/device.c
			src/transport/gige/camera/gvcp.c
			src/transport/gige/camera/gvcp_event.c
			src/transport/gige/camera/gvsp.c
			src/transport/gige/camera/gvsp_gendc.c
			src/transport/gige/camera/server.c
		PUBLIC genicam_common
	)
endif()

if(GC_BUILD_U3V_CAMERA)
	target_sources(genicam_camera_objects PRIVATE
		src/transport/u3v/camera/device.c
		src/transport/u3v/camera/u3vcp.c
		src/transport/u3v/camera/u3vsp.c
		src/transport/u3v/camera/usb_functionfs.c)
endif()

if(GC_BUILD_GENTL)
	if(NOT GC_BUILD_HOST)
		message(FATAL_ERROR "GC_BUILD_GENTL requires GC_BUILD_HOST")
	endif()
	if(NOT EXISTS "${GC_GENTL_INCLUDE_DIR}/GenTL.h")
		message(FATAL_ERROR "Set GC_GENTL_INCLUDE_DIR to the EMVA GenTL 1.6 header directory")
	endif()
	string(REPEAT ".." 16 xml_line)
	foreach(module IN ITEMS system interface device stream)
		set(xml "${CMAKE_CURRENT_SOURCE_DIR}/src/gentl/xml/${module}.xml")
		set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${xml}")
		file(READ "${xml}" xml_bytes HEX)
		file(SHA1 "${xml}" xml_sha1)
		string(REGEX REPLACE "(${xml_line})" "\\1\n" xml_bytes "${xml_bytes}")
		string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " xml_bytes "${xml_bytes}")
		string(REGEX REPLACE "(..)" "0x\\1, " xml_sha1 "${xml_sha1}")
		file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gentl-${module}.inc" "${xml_bytes}\n")
		file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gentl-${module}-sha1.inc" "${xml_sha1}\n")
	endforeach()
	set_target_properties(genicam_common_objects genicam_host_objects
		PROPERTIES POSITION_INDEPENDENT_CODE ON)
	add_library(genicam-gentl-objects OBJECT
		src/gentl/buffer.c
		src/gentl/composite.c
		src/gentl/event.c
		src/gentl/flow.c
		src/gentl/local.c
		src/gentl/payload.c
		src/gentl/producer.c
		src/gentl/port.c
		src/gentl/stream.c)
	set_target_properties(genicam-gentl-objects PROPERTIES
		POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
	target_compile_definitions(genicam-gentl-objects PRIVATE GCTLIDLL)
	target_include_directories(genicam-gentl-objects PRIVATE
		include src "${CMAKE_CURRENT_BINARY_DIR}")
	target_include_directories(genicam-gentl-objects SYSTEM PRIVATE "${GC_GENTL_INCLUDE_DIR}")
	gc_warnings(genicam-gentl-objects)
	add_library(genicam-gentl SHARED $<TARGET_OBJECTS:genicam-gentl-objects>)
	set_target_properties(genicam-gentl PROPERTIES
		PREFIX "" SUFFIX ".cti")
	target_link_libraries(genicam-gentl PRIVATE genicam::host)
	if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
		target_link_options(genicam-gentl PRIVATE "-Wl,--exclude-libs,ALL")
	elseif(MINGW)
		target_link_options(genicam-gentl PRIVATE "-Wl,--kill-at" "-static-libgcc")
	endif()
	gc_warnings(genicam-gentl)
	install(TARGETS genicam-gentl
		LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/gentl" COMPONENT runtime
		RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}/gentl" COMPONENT runtime)
	install(FILES docs/distribution.md
		DESTINATION ${CMAKE_INSTALL_DOCDIR} COMPONENT runtime)
	if(GC_GENTL_RUNTIME_NOTICE)
		install(FILES "${GC_GENTL_RUNTIME_NOTICE}"
			DESTINATION ${CMAKE_INSTALL_DOCDIR} COMPONENT runtime
			RENAME THIRD_PARTY_NOTICES.txt)
	endif()
endif()

# Keep the original archive and CMake target for existing applications.
add_library(genicam STATIC ${gc_objects})
add_library(genicam::genicam ALIAS genicam)
target_include_directories(genicam PUBLIC
	"$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
	"$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(genicam PRIVATE ${gc_dependencies})
gc_install_target(genicam compat)

if(GC_BUILD_DEMOS AND GC_BUILD_CAMERA)
	set(gc_demo_xml "${CMAKE_CURRENT_SOURCE_DIR}/demo/camera/camera.xml")
	add_executable(genicam-server demo/camera/server.c)
	target_compile_definitions(genicam-server PRIVATE GC_DEMO_XML_FILE="${gc_demo_xml}")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gc_demo_xml}")
	file(GENERATE OUTPUT "$<TARGET_FILE_DIR:genicam-server>/camera.xml"
		INPUT "${gc_demo_xml}")
	target_include_directories(genicam-server PRIVATE src)
	target_link_libraries(genicam-server PRIVATE genicam::camera)
	gc_warnings(genicam-server)
endif()

if(GC_BUILD_DEMOS AND GC_BUILD_HOST)
	add_executable(genicam-control demo/host/control.c)
	target_link_libraries(genicam-control PRIVATE genicam::host)
	gc_warnings(genicam-control)
endif()

if(GC_BUILD_DEMOS AND GC_BUILD_U3V_CAMERA)
	add_executable(genicam-u3v-server demo/camera/u3v.c)
	target_include_directories(genicam-u3v-server PRIVATE src)
	target_link_libraries(genicam-u3v-server PRIVATE genicam::camera)
	gc_warnings(genicam-u3v-server)
endif()

if(GC_BUILD_DEMOS AND GC_BUILD_U3V_HOST)
	add_executable(genicam-u3v-control demo/host/u3v.c)
	target_link_libraries(genicam-u3v-control PRIVATE genicam::host)
	gc_warnings(genicam-u3v-control)
endif()

if(GC_BUILD_DEMOS AND GC_BUILD_FWUPDATE)
	add_executable(genicam-fwupdate demo/host/fwupdate.c)
	target_link_libraries(genicam-fwupdate PRIVATE genicam::fwupdate)
	gc_warnings(genicam-fwupdate)
endif()

if(GC_BUILD_DEMOS AND GC_BUILD_GENTL)
	add_executable(genicam-gentl-control demo/host/gentl.c)
	target_include_directories(genicam-gentl-control PRIVATE src)
	target_include_directories(genicam-gentl-control SYSTEM PRIVATE "${GC_GENTL_INCLUDE_DIR}")
	target_link_libraries(genicam-gentl-control PRIVATE genicam-gentl genicam::host)
	gc_warnings(genicam-gentl-control)
endif()

if(BUILD_TESTING)
	add_subdirectory(tests)
endif()

configure_package_config_file(cmake/genicam-config.cmake.in
	"${CMAKE_CURRENT_BINARY_DIR}/genicam-config.cmake"
	INSTALL_DESTINATION "${gc_install_config}")
write_basic_package_version_file(
	"${CMAKE_CURRENT_BINARY_DIR}/genicam-config-version.cmake"
	COMPATIBILITY SameMinorVersion)

install(DIRECTORY include/genicam DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
	COMPONENT development)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/genicam-config.cmake"
	      "${CMAKE_CURRENT_BINARY_DIR}/genicam-config-version.cmake"
	DESTINATION "${gc_install_config}" COMPONENT development)
if(GC_BUILD_FWUPDATE)
	install(FILES cmake/genicam-pcre2.cmake DESTINATION "${gc_install_config}"
		COMPONENT development)
endif()
install(FILES docs/distribution.md
	DESTINATION ${CMAKE_INSTALL_DOCDIR} COMPONENT development)

if(WIN32)
	set(CPACK_GENERATOR ZIP)
else()
	set(CPACK_GENERATOR TGZ)
endif()
if(CMAKE_SYSTEM_PROCESSOR)
	set(CPACK_SYSTEM_NAME "${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)
set(CPACK_COMPONENTS_GROUPING IGNORE)
set(CPACK_PACKAGE_CHECKSUM SHA256)
include(CPack)
