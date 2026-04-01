# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(watch-apms)

# Read .env file
if(EXISTS "${CMAKE_SOURCE_DIR}/.env")
    file(STRINGS "${CMAKE_SOURCE_DIR}/.env" ENV_VARS)
    foreach(VAR ${ENV_VARS})
        if(VAR MATCHES "^FIREBASE_PROJECT_ID=(.*)$")
            set(FIREBASE_PROJECT_ID "${CMAKE_MATCH_1}")
        elseif(VAR MATCHES "^FIREBASE_API_KEY=(.*)$")
            set(FIREBASE_API_KEY "${CMAKE_MATCH_1}")
        elseif(VAR MATCHES "^WIFI_SSID=(.*)$")
            set(WIFI_SSID "${CMAKE_MATCH_1}")
        elseif(VAR MATCHES "^WIFI_PASS=(.*)$")
            set(WIFI_PASS "${CMAKE_MATCH_1}")
        endif()
    endforeach()

    # Values from .env may contain characters that must be passed as string literals.
    string(REPLACE "\\" "\\\\" FIREBASE_PROJECT_ID_ESC "${FIREBASE_PROJECT_ID}")
    string(REPLACE "\"" "\\\"" FIREBASE_PROJECT_ID_ESC "${FIREBASE_PROJECT_ID_ESC}")
    string(REPLACE "\\" "\\\\" FIREBASE_API_KEY_ESC "${FIREBASE_API_KEY}")
    string(REPLACE "\"" "\\\"" FIREBASE_API_KEY_ESC "${FIREBASE_API_KEY_ESC}")
    string(REPLACE "\\" "\\\\" WIFI_SSID_ESC "${WIFI_SSID}")
    string(REPLACE "\"" "\\\"" WIFI_SSID_ESC "${WIFI_SSID_ESC}")
    string(REPLACE "\\" "\\\\" WIFI_PASS_ESC "${WIFI_PASS}")
    string(REPLACE "\"" "\\\"" WIFI_PASS_ESC "${WIFI_PASS_ESC}")

    # Inject definitions only for the main app component.
    idf_component_get_property(main_lib main COMPONENT_LIB)
    target_compile_definitions(${main_lib} PRIVATE
        FIREBASE_PROJECT_ID=\"${FIREBASE_PROJECT_ID_ESC}\"
        FIREBASE_API_KEY=\"${FIREBASE_API_KEY_ESC}\"
        WIFI_SSID=\"${WIFI_SSID_ESC}\"
        WIFI_PASS=\"${WIFI_PASS_ESC}\"
    )
endif()
