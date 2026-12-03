cmake_minimum_required(VERSION 3.14)
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()
project(lime_thumb LANGUAGES CXX)

add_library(lime_thumb SHARED
  "thumb_provider.cpp"
  "decoders.cpp"
  "third_party_impl.cpp"
  "lime_thumb.def"
)

target_compile_features(lime_thumb PRIVATE cxx_std_17)

# 静态链接 CRT，确保在无 VC++ Redistributable 的系统下也能被 dllhost.exe 直接加载
set_property(TARGET lime_thumb PROPERTY
  MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

# 自己的代码开启 /W4，第三方单头文件实现关闭冗余警告
set_source_files_properties("thumb_provider.cpp" "decoders.cpp"
  PROPERTIES COMPILE_OPTIONS "/W4;/EHsc;/utf-8"
)
set_source_files_properties("third_party_impl.cpp"
  PROPERTIES COMPILE_OPTIONS "/W0;/EHsc;/utf-8"
)

target_include_directories(lime_thumb PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(lime_thumb PRIVATE
  "advapi32.lib"
  "gdi32.lib"
  "ole32.lib"
  "shell32.lib"
  "windowscodecs.lib"
)
