# Stand-in so that the PC project configures without an SDL2 package: only the
# source list and the compile settings are taken from that configure run.
if(NOT TARGET SDL2::SDL2)
    add_library(SDL2::SDL2 INTERFACE IMPORTED)
endif()
