if(NOT DEFINED AUDIO_IO_SOURCE_DIR OR
   NOT DEFINED AUDIO_IO_BUILD_DIR OR
   NOT DEFINED AUDIO_IO_CONFIG)
    message(FATAL_ERROR
        "Set AUDIO_IO_SOURCE_DIR, AUDIO_IO_BUILD_DIR, and AUDIO_IO_CONFIG")
endif()

get_filename_component(_repository_root
    "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
get_filename_component(_source_dir
    "${AUDIO_IO_SOURCE_DIR}" ABSOLUTE BASE_DIR "${_repository_root}")
get_filename_component(_build_dir
    "${AUDIO_IO_BUILD_DIR}" ABSOLUTE BASE_DIR "${_repository_root}")

set(_cache "${_build_dir}/CMakeCache.txt")
if(NOT EXISTS "${_cache}")
    message(FATAL_ERROR "Build cache not found: ${_cache}")
endif()

function(read_cache_value key output)
    file(STRINGS "${_cache}" _entry REGEX "^${key}(:[^=]+)?=")
    if(NOT _entry)
        set(${output} "" PARENT_SCOPE)
        return()
    endif()
    string(REGEX REPLACE "^[^=]*=" "" _value "${_entry}")
    set(${output} "${_value}" PARENT_SCOPE)
endfunction()

function(run_checked description)
    execute_process(
        ${ARGN}
        RESULT_VARIABLE _result
        OUTPUT_VARIABLE _stdout
        ERROR_VARIABLE _stderr)
    if(NOT _result STREQUAL "0")
        message(FATAL_ERROR
            "${description} failed (${_result})\n${_stdout}${_stderr}")
    endif()
    if(NOT "${_stdout}" STREQUAL "")
        message(STATUS "${_stdout}")
    endif()
endfunction()

read_cache_value(CMAKE_GENERATOR _generator)
read_cache_value(CMAKE_GENERATOR_PLATFORM _platform)
read_cache_value(CMAKE_GENERATOR_TOOLSET _toolset)
read_cache_value(CMAKE_CONFIGURATION_TYPES _configuration_types)
read_cache_value(CMAKE_CXX_COMPILER _cxx_compiler)
read_cache_value(CMAKE_INSTALL_LIBDIR _install_libdir)
if(NOT _install_libdir)
    set(_install_libdir "lib")
endif()
if(NOT _generator)
    message(FATAL_ERROR "CMAKE_GENERATOR was not found in ${_cache}")
endif()

set(_validation_dir "${_build_dir}/package-consumer-validation")
set(_prefix "${_validation_dir}/install")
set(_consumer_build "${_validation_dir}/consumer-build")
set(_consumer_source "${_source_dir}/tests/package-consumer")

run_checked("Installing audio-io package"
    COMMAND "${CMAKE_COMMAND}" --install "${_build_dir}"
        --config "${AUDIO_IO_CONFIG}" --prefix "${_prefix}")

set(_configure_command
    "${CMAKE_COMMAND}" -S "${_consumer_source}" -B "${_consumer_build}"
    -G "${_generator}" "-DCMAKE_PREFIX_PATH=${_prefix}")
if(_platform)
    list(APPEND _configure_command -A "${_platform}")
endif()
if(_toolset)
    list(APPEND _configure_command -T "${_toolset}")
endif()
if(_cxx_compiler)
    list(APPEND _configure_command "-DCMAKE_CXX_COMPILER=${_cxx_compiler}")
endif()
if(NOT _configuration_types)
    list(APPEND _configure_command "-DCMAKE_BUILD_TYPE=${AUDIO_IO_CONFIG}")
endif()
run_checked("Configuring external package consumer" COMMAND ${_configure_command})

run_checked("Building external package consumer"
    COMMAND "${CMAKE_COMMAND}" --build "${_consumer_build}"
        --config "${AUDIO_IO_CONFIG}")

set(_consumer_executable "")
foreach(_candidate
        "${_consumer_build}/${AUDIO_IO_CONFIG}/audio-io-package-consumer.exe"
        "${_consumer_build}/audio-io-package-consumer.exe"
        "${_consumer_build}/${AUDIO_IO_CONFIG}/audio-io-package-consumer"
        "${_consumer_build}/audio-io-package-consumer")
    if(EXISTS "${_candidate}")
        set(_consumer_executable "${_candidate}")
        break()
    endif()
endforeach()
if(NOT _consumer_executable)
    message(FATAL_ERROR "Built package consumer executable was not found")
endif()

if(WIN32)
    set(ENV{PATH} "${_prefix}/bin;$ENV{PATH}")
elseif(APPLE)
    set(ENV{DYLD_LIBRARY_PATH} "${_prefix}/${_install_libdir}:${_prefix}/lib:$ENV{DYLD_LIBRARY_PATH}")
else()
    set(ENV{LD_LIBRARY_PATH} "${_prefix}/${_install_libdir}:${_prefix}/lib:$ENV{LD_LIBRARY_PATH}")
endif()

run_checked("Running external package consumer"
    COMMAND "${_consumer_executable}")

if(APPLE)
    set(ENV{DYLD_LIBRARY_PATH} "")
elseif(UNIX)
    set(ENV{LD_LIBRARY_PATH} "")
endif()
set(_cli_executable
    "${_prefix}/bin/audio-io-cli${CMAKE_EXECUTABLE_SUFFIX}")
run_checked("Running installed audio-io CLI"
    COMMAND "${_cli_executable}" --help)
message(STATUS "Installed-package consumer validation passed (${AUDIO_IO_CONFIG})")
