# The updater of the Windows application. It also builds alone, so that its test
# runs on Windows without the rest of the app: cmake -S updater -B build/updater
cmake_minimum_required(VERSION 3.24)
cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH root)
file(STRINGS "${root}/VERSION" SLATE_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${root}/VERSION")
project(SlateUpdate VERSION ${SLATE_VERSION} LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_library(slate_update STATIC ${root}/src/windows/release.cpp ${root}/src/windows/download.cpp
    ${root}/src/windows/install.cpp ${root}/src/windows/update_errors.cpp)
target_include_directories(slate_update PUBLIC ${root}/src)
target_compile_definitions(slate_update
  PUBLIC SLATE_VERSION_NUMBERS=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH}
         UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(slate_update PUBLIC advapi32 bcrypt ole32 shell32 user32 userenv version winhttp)
if(MSVC)
  target_compile_options(slate_update PUBLIC /utf-8 /W4 /permissive-)
else()
  target_compile_options(slate_update PUBLIC -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(slate_update_tests ${root}/tests/updates.cpp)
  target_link_libraries(slate_update_tests PRIVATE slate_update)
  if(MINGW)
    target_link_options(slate_update_tests PRIVATE -static)
  endif()
  add_test(NAME updates COMMAND slate_update_tests "${CMAKE_CURRENT_LIST_DIR}/slate.ticket"
           "${root}/dist/SlateVNCViewer.exe")
endif()
