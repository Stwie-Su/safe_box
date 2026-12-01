# i.MX6ULL 使用与目标 rootfs 配套的 Buildroot 工具链。
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(SAFE_BUILDROOT_HOST "$ENV{HOME}/100ask_imx6ull-sdk/Buildroot_2020.02.x/output/host"
    CACHE PATH "Buildroot output/host")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES SAFE_BUILDROOT_HOST)
set(BR_HOST "${SAFE_BUILDROOT_HOST}")
set(SYSROOT  ${BR_HOST}/arm-buildroot-linux-gnueabihf/sysroot)

set(CMAKE_C_COMPILER   ${BR_HOST}/bin/arm-buildroot-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER ${BR_HOST}/bin/arm-buildroot-linux-gnueabihf-g++)

set(CMAKE_SYSROOT ${SYSROOT})
set(CMAKE_FIND_ROOT_PATH ${SYSROOT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)    # 程序(python/pkg-config)用宿主机
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# FreeType headers live under sysroot/usr/include/freetype2. LVGL's FindFreetype sets cache
# variables but does not propagate them to the project's lvgl_linux target, causing evdev.c
# (which includes lvgl_private.h -> lv_freetype_private.h) to fail with ft2build.h not found.
if(EXISTS ${CMAKE_SYSROOT}/usr/include/freetype2)
    include_directories(SYSTEM ${CMAKE_SYSROOT}/usr/include/freetype2)
endif()

# 让 pkg-config 找到交叉 sysroot 里的 libevdev（否则会找到宿主机 x86 版导致链接错误）
set(ENV{PKG_CONFIG_LIBDIR} "${SYSROOT}/usr/lib/pkgconfig:${SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${SYSROOT}")
