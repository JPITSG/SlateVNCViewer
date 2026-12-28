# Static libraries with pinned hashes. LibreSSL provides TLS, including the anonymous
# key exchange that many VNC servers use, and libjpeg-turbo decodes Tight's JPEG areas.
include(FetchContent)
include(ExternalProject)
set(deps_flags "")
if(NOT MSVC)
  # Keep build paths out of the executable.
  set(deps_flags "-ffile-prefix-map=${CMAKE_BINARY_DIR}=. -ffunction-sections -fdata-sections")
endif()
set(deps_args -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR> -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_POLICY_DEFAULT_CMP0091=NEW "-DCMAKE_MSVC_RUNTIME_LIBRARY=${CMAKE_MSVC_RUNTIME_LIBRARY}"
    "-DCMAKE_C_FLAGS=${deps_flags}" "-DCMAKE_ASM_FLAGS=${deps_flags}")
if(CMAKE_TOOLCHAIN_FILE)
  get_filename_component(toolchain "${CMAKE_TOOLCHAIN_FILE}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")
  list(APPEND deps_args "-DCMAKE_TOOLCHAIN_FILE=${toolchain}")
endif()
function(slate_static name)
  cmake_parse_arguments(D "" "URL;HASH" "ARGS;LIBS;PARTS" ${ARGN})
  set(prefix "${CMAKE_BINARY_DIR}/deps/${name}")
  set(files "")
  foreach(lib IN LISTS D_LIBS)
    list(APPEND files "${prefix}/lib/${CMAKE_STATIC_LIBRARY_PREFIX}${lib}${CMAKE_STATIC_LIBRARY_SUFFIX}")
  endforeach()
  set(install "")
  foreach(part IN LISTS D_PARTS)
    list(APPEND install COMMAND "${CMAKE_COMMAND}" --install "<BINARY_DIR>/${part}" --config "$<CONFIG>")
  endforeach()
  if(install)
    list(POP_FRONT install)
    list(PREPEND install INSTALL_COMMAND)
  endif()
  ExternalProject_Add(${name}_build URL "${D_URL}" URL_HASH "SHA256=${D_HASH}" PREFIX "${prefix}"
    INSTALL_DIR "${prefix}" CMAKE_ARGS ${deps_args} ${D_ARGS} BUILD_BYPRODUCTS ${files}
    UPDATE_DISCONNECTED ON ${install})
  file(MAKE_DIRECTORY "${prefix}/include")
  add_library(slate_${name} INTERFACE)
  add_dependencies(slate_${name} ${name}_build)
  target_include_directories(slate_${name} SYSTEM INTERFACE "${prefix}/include")
  target_link_libraries(slate_${name} INTERFACE ${files})
  set(${name}_SOURCE "${prefix}/src/${name}_build" PARENT_SCOPE)
endfunction()

# Installing all of LibreSSL would also put sample settings into OPENSSLDIR, outside of the build folder.
slate_static(tls
  URL https://ftp.openbsd.org/pub/OpenBSD/LibreSSL/libressl-4.4.1.tar.gz
  HASH 290cdf1b53c086255dc302f118b98602a444e9ae6d11e9bfdd8c9b1b60aa3a22
  LIBS ssl crypto
  PARTS include crypto ssl
  ARGS -DLIBRESSL_APPS=OFF -DLIBRESSL_TESTS=OFF -DENABLE_NC=OFF -DBUILD_SHARED_LIBS=OFF
       -DOPENSSLDIR=/nonexistent)
if(WIN32)
  target_link_libraries(slate_tls INTERFACE ws2_32 bcrypt ntdll)
endif()

if(MSVC)
  set(jpeg_library turbojpeg-static)
else()
  set(jpeg_library turbojpeg)
endif()
slate_static(jpeg
  URL https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz
  HASH 6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a
  LIBS ${jpeg_library}
  ARGS -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_TURBOJPEG=ON -DWITH_TOOLS=OFF -DWITH_TESTS=OFF)

# Isolate the library's switches from the app's CTest settings.
function(slate_compression)
  set(BUILD_TESTING OFF)
  set(BUILD_SHARED_LIBS OFF)
  set(ZLIB_COMPAT ON)
  set(WITH_RUNTIME_CPU_DETECTION ON)
  set(WITH_NATIVE_INSTRUCTIONS OFF)
  FetchContent_Declare(zng
    URL https://github.com/zlib-ng/zlib-ng/archive/refs/tags/2.3.3.tar.gz
    URL_HASH SHA256=f9c65aa9c852eb8255b636fd9f07ce1c406f061ec19a2e7d508b318ca0c907d1)
  FetchContent_MakeAvailable(zng)
  set(ZNG_LICENSE "${zng_SOURCE_DIR}/LICENSE.md" PARENT_SCOPE)
endfunction()
slate_compression()
