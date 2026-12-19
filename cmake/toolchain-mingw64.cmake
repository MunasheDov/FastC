# Cross-compilation toolchain for native Windows x64 standalone exports (zero external DLLs).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(DEFINED ENV{WIN_CC} AND NOT "$ENV{WIN_CC}" STREQUAL "")
    set(CMAKE_C_COMPILER "$ENV{WIN_CC}")
else()
    set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
endif()

find_program(FASTC_MINGW_AR NAMES x86_64-w64-mingw32-gcc-ar x86_64-w64-mingw32-ar)
if(FASTC_MINGW_AR)
    set(CMAKE_AR "${FASTC_MINGW_AR}" CACHE FILEPATH "MinGW archiver")
endif()
find_program(FASTC_MINGW_RANLIB NAMES x86_64-w64-mingw32-gcc-ranlib x86_64-w64-mingw32-ranlib)
if(FASTC_MINGW_RANLIB)
    set(CMAKE_RANLIB "${FASTC_MINGW_RANLIB}" CACHE FILEPATH "MinGW ranlib")
endif()

if(DEFINED ENV{WIN_WINDRES} AND NOT "$ENV{WIN_WINDRES}" STREQUAL "")
    set(FASTC_WINDRES "$ENV{WIN_WINDRES}" CACHE FILEPATH "Windows resource compiler")
else()
    set(FASTC_WINDRES x86_64-w64-mingw32-windres CACHE FILEPATH "Windows resource compiler")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

set(FASTC_TARGET_PLATFORM "win-x64" CACHE STRING "FastC target platform" FORCE)
