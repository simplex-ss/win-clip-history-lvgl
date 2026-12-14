cmake_minimum_required(VERSION 3.16)
project(win-clip-history-lvgl C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# LVGL (vendored by scripts/fetch-lvgl.sh into ./lvgl, gitignored)
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/lvgl/CMakeLists.txt)
  message(FATAL_ERROR "lvgl/ not found. Run ./scripts/fetch-lvgl.sh first.")
endif()
set(LV_CONF_PATH ${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h CACHE STRING "" FORCE)
set(LV_CONF_BUILD_DISABLE_EXAMPLES ON)
set(LV_CONF_BUILD_DISABLE_DEMOS ON)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_check_modules(FREETYPE REQUIRED freetype2)
find_package(X11 REQUIRED)
add_subdirectory(lvgl)
target_include_directories(lvgl PUBLIC ${FREETYPE_INCLUDE_DIRS} ${SDL2_INCLUDE_DIRS})
target_link_libraries(lvgl PUBLIC ${FREETYPE_LIBRARIES} ${SDL2_LIBRARIES})

add_executable(win-clip-history-lvgl
  src/main.c
  src/ui/icons.c
)
target_include_directories(win-clip-history-lvgl PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/src/ui
  ${SDL2_INCLUDE_DIRS}
  ${FREETYPE_INCLUDE_DIRS}
)
target_link_libraries(win-clip-history-lvgl PRIVATE
  lvgl
  ${SDL2_LIBRARIES}
  ${FREETYPE_LIBRARIES}
  X11
  pthread
  m
)
target_compile_options(win-clip-history-lvgl PRIVATE -Wall -Wextra -Wno-unused-parameter)
