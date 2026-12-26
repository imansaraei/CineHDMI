cmake_minimum_required(VERSION 3.22.1)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

project("questuvc")

# 16 KB page size alignment for Android 15+ (API 35+)
add_link_options(-Wl,-z,max-page-size=16384)

set(USB_VIDEO_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../usb-video/app/src/main/cpp")

add_subdirectory("${USB_VIDEO_CPP}/libusb" "${CMAKE_CURRENT_BINARY_DIR}/libusb")
add_subdirectory("${USB_VIDEO_CPP}/libuvc" "${CMAKE_CURRENT_BINARY_DIR}/libuvc")
add_subdirectory("${USB_VIDEO_CPP}/libyuv" "${CMAKE_CURRENT_BINARY_DIR}/libyuv")

add_library(${CMAKE_PROJECT_NAME} SHARED
    QuestVulkanBridge.cpp
    QuestVideoStreamer.cpp
    UsbAudioStreamer.cpp
    QuestUvcJni.cpp
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/unity"
)

target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    VK_USE_PLATFORM_ANDROID_KHR
    VK_NO_PROTOTYPES
)

target_link_libraries(${CMAKE_PROJECT_NAME}
    usb
    libuvc
    libyuv
    android
    aaudio
    jnigraphics
    log
    c++_static
    c++abi
)
