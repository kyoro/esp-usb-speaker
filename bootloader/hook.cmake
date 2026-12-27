# Include this from bootloader_components/usb_speaker/CMakeLists.txt of a project.
get_filename_component(usb_speaker_dir "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
idf_component_register(SRCS "${usb_speaker_dir}/bootloader/hook.c"
                       INCLUDE_DIRS "${usb_speaker_dir}/src"
                       REQUIRES hal soc)
# Nothing refers to the hook, so the linker would drop it.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u bootloader_hooks_include")
