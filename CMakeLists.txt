cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(GSPLAT_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_gsplat.c
        ${CMAKE_CURRENT_SOURCE_DIR}/splat_load.c
        ${CMAKE_CURRENT_SOURCE_DIR}/splat_render.c
        ${CMAKE_CURRENT_SOURCE_DIR}/zstddeclib.c
)

# No third-party archive. zlib (emscripten's port) inflates SPZ up to version 3;
# zstddeclib.c, zstd's decoder in a single file, reads version 4.
SET(GSPLAT_LIBS)

SET(GSPLAT_INC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_filter(gsplat
        "${GSPLAT_SRC}"
        "${GSPLAT_LIBS}"
        []
        ""
        "${GSPLAT_INC}"
        "-s USE_ZLIB=1 -lz"
        "1")
