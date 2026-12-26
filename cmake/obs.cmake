# 下载 OBS 源码和官方预编译依赖，只构建插件要链接的 libobs，装进 .deps。
# 版本与哈希取自 https://github.com/obsproject/obs-plugintemplate 的 buildspec.json。
set(OBS_VERSION 31.1.1)
set(OBS_SHA256 2c8427c10b55ac6d68008df2e9a3e82f4647aaad18f105e30d4713c2de678ccf)
set(OBS_DEPS_VERSION 2025-07-11)
set(OBS_DEPS_SHA256 c8c642c1070dc31ce9a0f1e4cef5bb992f4bff4882255788b5da12129e85caa7)

set(_deps "${CMAKE_CURRENT_SOURCE_DIR}/.deps")
set(_prebuilt "${_deps}/obs-deps-${OBS_DEPS_VERSION}")
set(_libobs "${_deps}/libobs-${OBS_VERSION}")
list(APPEND CMAKE_PREFIX_PATH "${_libobs}" "${_prebuilt}")

if(NOT EXISTS "${_libobs}/ready")
  set(_source "${_deps}/obs-studio-${OBS_VERSION}")
  set(_github https://github.com/obsproject)
  message(STATUS "Downloading OBS ${OBS_VERSION}")
  file(DOWNLOAD "${_github}/obs-studio/archive/refs/tags/${OBS_VERSION}.zip" "${_deps}/obs.zip"
       EXPECTED_HASH SHA256=${OBS_SHA256})
  file(DOWNLOAD "${_github}/obs-deps/releases/download/${OBS_DEPS_VERSION}/windows-deps-${OBS_DEPS_VERSION}-x64.zip"
       "${_deps}/obs-deps.zip" EXPECTED_HASH SHA256=${OBS_DEPS_SHA256})
  file(REMOVE_RECURSE "${_source}" "${_prebuilt}" "${_libobs}")
  file(ARCHIVE_EXTRACT INPUT "${_deps}/obs.zip" DESTINATION "${_deps}")
  file(ARCHIVE_EXTRACT INPUT "${_deps}/obs-deps.zip" DESTINATION "${_prebuilt}")

  message(STATUS "Building libobs")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${_source}" -B "${_source}/build" -G "${CMAKE_GENERATOR}"
            -A "x64,version=${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}" -DOBS_CMAKE_VERSION=3.0.0
            -DOBS_VERSION_OVERRIDE=${OBS_VERSION} -DENABLE_PLUGINS=OFF -DENABLE_FRONTEND=OFF -DENABLE_SCRIPTING=OFF
            "-DCMAKE_PREFIX_PATH=${_prebuilt}"
    OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${_source}/build" --target obs-frontend-api --config Release --parallel
    OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${_source}/build" --component Development --config Release
            --prefix "${_libobs}"
    OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
  file(TOUCH "${_libobs}/ready")
endif()

# 只构建了 Release 版 libobs，其余配置也链接它。
set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release)
set(CMAKE_MAP_IMPORTED_CONFIG_DEBUG Release)
find_package(libobs REQUIRED)
