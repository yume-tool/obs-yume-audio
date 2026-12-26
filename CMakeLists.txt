cmake_minimum_required(VERSION 3.28)
project(obs-yume-audio VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  add_compile_options(/W4 /utf-8 /permissive- /Zc:__cplusplus)
else()
  add_compile_options(-Wall -Wextra)
endif()

# 读取与换算不依赖 OBS，任何平台都能测试。
add_library(yume-reader STATIC src/ring_reader.cpp src/timeline.cpp src/pcm.cpp)
target_include_directories(yume-reader PUBLIC src)

enable_testing()
find_package(Threads REQUIRED)
foreach(name reader timeline)
  add_executable(${name}_test tests/${name}_test.cpp)
  target_link_libraries(${name}_test PRIVATE yume-reader Threads::Threads)
  add_test(NAME ${name} COMMAND ${name}_test)
  set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endforeach()

if(WIN32)
  include(cmake/obs.cmake)

  add_library(obs-yume-audio MODULE src/plugin.cpp)
  target_link_libraries(obs-yume-audio PRIVATE yume-reader OBS::libobs)
  target_compile_definitions(obs-yume-audio PRIVATE UNICODE PLUGIN_VERSION="${PROJECT_VERSION}")
  configure_file(cmake/version.rc.in version.rc @ONLY)
  target_sources(obs-yume-audio PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
  target_compile_options(obs-yume-audio PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/Zi>)
  target_link_options(obs-yume-audio PRIVATE /DEBUG /INCREMENTAL:NO /OPT:REF /OPT:ICF)

  add_executable(fake_game tests/fake_game.cpp)
  target_include_directories(fake_game PRIVATE src)

  # 安装目录就是 OBS 的插件目录结构，可直接放进 %ProgramData%\obs-studio\plugins。
  install(TARGETS obs-yume-audio RUNTIME DESTINATION obs-yume-audio/bin/64bit LIBRARY DESTINATION obs-yume-audio/bin/64bit)
  install(DIRECTORY data/ DESTINATION obs-yume-audio/data)
  install(FILES LICENSE DESTINATION obs-yume-audio)
endif()
