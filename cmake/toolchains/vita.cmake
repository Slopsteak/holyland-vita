# The PS Vita, with VitaSDK's GCC (docs/port/VITA.md). VITASDK names its folder; ~/vitasdk if it is not set.
if(NOT DEFINED ENV{VITASDK})
    set(ENV{VITASDK} "$ENV{HOME}/vitasdk")
endif()
include("$ENV{VITASDK}/share/vita.toolchain.cmake")
set(KF4_ARM32 ON)
set(KF4_VITA ON)
# -O3 for -O2: map 9's game work took 20.1 ms a vblank for 21.7 on a Vita (docs/port/VITA.md). Both 32-bit builds, so
# that what is tested under qemu is compiled as on the Vita.
set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O3 -g -DNDEBUG" CACHE STRING "")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "-O3 -g -DNDEBUG" CACHE STRING "")
