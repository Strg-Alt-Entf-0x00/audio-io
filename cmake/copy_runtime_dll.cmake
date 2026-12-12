# copy_runtime_dll.cmake - Safely copies the built audio-io shared library
# next to test/tool/example executables on Windows builds.
# Invoked as a POST_BUILD custom command with:
#   -DAUDIO_IO_SOURCE=<path-to-dll>
#   -DAUDIO_IO_DESTINATION=<path-to-dest-dll>

if(NOT DEFINED AUDIO_IO_SOURCE OR NOT DEFINED AUDIO_IO_DESTINATION)
    message(FATAL_ERROR "copy_runtime_dll.cmake requires AUDIO_IO_SOURCE and AUDIO_IO_DESTINATION")
endif()

if(NOT EXISTS "${AUDIO_IO_SOURCE}")
    message(FATAL_ERROR "Runtime library not found: ${AUDIO_IO_SOURCE}")
endif()

get_filename_component(_src_abs "${AUDIO_IO_SOURCE}" ABSOLUTE)
get_filename_component(_dst_abs "${AUDIO_IO_DESTINATION}" ABSOLUTE)

if(_src_abs STREQUAL _dst_abs)
    return()
endif()

get_filename_component(_dst_dir "${_dst_abs}" DIRECTORY)
file(MAKE_DIRECTORY "${_dst_dir}")
file(COPY_FILE "${_src_abs}" "${_dst_abs}" ONLY_IF_DIFFERENT)
