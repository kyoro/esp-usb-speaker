idf_component_register(SRCS "src/usb_speaker.cpp" "src/uac.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_common
                       PRIV_REQUIRES usb hal soc esp_timer
                       # Keeps the constructor that gives the PHY to the host at startup.
                       WHOLE_ARCHIVE)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wall -Wextra)
