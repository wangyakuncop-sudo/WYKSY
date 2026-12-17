cmake_minimum_required(VERSION 3.20)
project(WI.Speech.Tsf CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(WI.Speech.Tsf SHARED
    src/SpeechTsf.cpp
    src/DllMain.cpp
    src/WI.Speech.Tsf.def
)

# 已加载进目标进程的 DLL 会被锁定，无法覆盖。迭代时用 -DWI_TSF_TAG=-v2 产出新文件名，
# 重新注册指向新文件即可（旧进程继续用旧版本，直到它重启）。
set(WI_TSF_TAG "" CACHE STRING "suffix appended to the built DLL file name")

set_target_properties(WI.Speech.Tsf PROPERTIES
    OUTPUT_NAME "WI.Speech.Tsf${WI_TSF_TAG}"
    PREFIX ""
)

target_compile_definitions(WI.Speech.Tsf PRIVATE
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

if (MSVC)
    target_compile_options(WI.Speech.Tsf PRIVATE /utf-8 /W3 /EHsc)
    # TIP 会被加载进每一个目标应用进程，别引入 CRT 的额外依赖问题
    target_link_options(WI.Speech.Tsf PRIVATE /INCREMENTAL:NO)
endif()

target_link_libraries(WI.Speech.Tsf PRIVATE ole32 oleaut32 user32 kernel32 uuid)
