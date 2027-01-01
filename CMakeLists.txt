cmake_minimum_required(VERSION 3.20)
project(PumpkinLoader LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the loader must not depend on a specific VC++ redistributable version.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
string(REPLACE "/EHsc" "/EHa" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
# Reproducible builds: same source = byte-identical files (so the installer can tell real updates apart).
add_compile_options(/Brepro)
add_link_options(/Brepro)

# Third party: MinHook (BSD-2) for function hooks.
add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde64.c)
target_include_directories(minhook PUBLIC third_party/minhook/include)

# 1) Proxy (legacy, not shipped since 0.7): sits in the game's xinput1_3.dll slot, forwards XInput,
#    starts the core. PumpkinLoader.exe now loads the core into the game instead.
add_library(proxy SHARED proxy/proxy.cpp proxy/xinput1_3.def)
target_compile_options(proxy PRIVATE /W4 /permissive- /utf-8)
set_target_properties(proxy PROPERTIES OUTPUT_NAME "xinput1_3")

# 2) Core: the C++ backbone.
add_library(core SHARED
    core/dllmain.cpp core/log.cpp core/scan.cpp core/engine.cpp core/dump.cpp
    core/reflect.cpp core/hooks.cpp core/api.cpp core/mods.cpp core/chat.cpp
    core/console.cpp core/content.cpp core/texture.cpp core/footsteps.cpp core/datatable.cpp)
target_compile_options(core PRIVATE /W4 /permissive- /utf-8)
target_include_directories(core PRIVATE core include third_party)
target_link_libraries(core PRIVATE minhook)
set_target_properties(core PROPERTIES OUTPUT_NAME "PumpkinLoader")

# 4) Lua 5.4 (MIT) as a static library, and the Lua module DLL on top of the public API.
file(GLOB LUA_SOURCES third_party/lua/src/*.c)
list(REMOVE_ITEM LUA_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua/src/lua.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua/src/luac.c")
add_library(lua54 STATIC ${LUA_SOURCES})
target_include_directories(lua54 PUBLIC third_party/lua/src)

add_library(luamodule SHARED lua/luamodule.cpp)
target_compile_options(luamodule PRIVATE /W3 /permissive- /utf-8 /bigobj)
target_include_directories(luamodule PRIVATE include third_party)
target_link_libraries(luamodule PRIVATE lua54)
set_target_properties(luamodule PROPERTIES OUTPUT_NAME "PumpkinLoader.Lua")

# Mods (examples/) are kept out of the loader's GitHub repo: they are built only when the folder is there.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples")
# 3) Example C++ mod -> build/mods/HelloMod/{HelloMod.dll, mod.json}
add_library(HelloMod SHARED examples/HelloMod/HelloMod.cpp)
target_compile_options(HelloMod PRIVATE /W4 /permissive- /utf-8)
target_include_directories(HelloMod PRIVATE include)
set_target_properties(HelloMod PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/HelloMod"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/HelloMod")
configure_file(examples/HelloMod/mod.json "${CMAKE_BINARY_DIR}/mods/HelloMod/mod.json" COPYONLY)

# 5) More examples -> build/mods/<Name>/
add_library(BothMod SHARED examples/BothMod/BothMod.cpp)
target_include_directories(BothMod PRIVATE include)
set_target_properties(BothMod PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/BothMod"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/BothMod")
foreach(f mod.json main.lua)
    configure_file(examples/BothMod/${f} "${CMAKE_BINARY_DIR}/mods/BothMod/${f}" COPYONLY)
    configure_file(examples/HelloLua/${f} "${CMAKE_BINARY_DIR}/mods/HelloLua/${f}" COPYONLY)
endforeach()

# Content-only example (no code) -> build/mods/TextureExample/
foreach(f mod.json content.json assets/potato.png)
    configure_file(examples/TextureExample/${f} "${CMAKE_BINARY_DIR}/mods/TextureExample/${f}" COPYONLY)
endforeach()

# Cheats mod (god, fly, noclip, speed) -> build/mods/PumpkinCheats/
add_library(PumpkinCheats SHARED examples/PumpkinCheats/PumpkinCheats.cpp)
target_compile_options(PumpkinCheats PRIVATE /W4 /permissive- /utf-8)
target_include_directories(PumpkinCheats PRIVATE include)
set_target_properties(PumpkinCheats PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinCheats"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinCheats")
foreach(f mod.json cheats.ini)
    configure_file(examples/PumpkinCheats/${f} "${CMAKE_BINARY_DIR}/mods/PumpkinCheats/${f}" COPYONLY)
endforeach()

# Camera mod (first person; cinematic camera later) -> build/mods/PumpkinCamera/
add_library(PumpkinCamera SHARED examples/PumpkinCamera/PumpkinCamera.cpp)
target_compile_options(PumpkinCamera PRIVATE /W4 /permissive- /utf-8)
target_include_directories(PumpkinCamera PRIVATE include)
set_target_properties(PumpkinCamera PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinCamera"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinCamera")
foreach(f mod.json camera.ini)
    configure_file(examples/PumpkinCamera/${f} "${CMAKE_BINARY_DIR}/mods/PumpkinCamera/${f}" COPYONLY)
endforeach()

# Skill tree / XP mod -> build/mods/PumpkinSkills/
add_library(PumpkinSkills SHARED examples/PumpkinSkills/PumpkinSkills.cpp)
target_compile_options(PumpkinSkills PRIVATE /W4 /permissive- /utf-8)
target_include_directories(PumpkinSkills PRIVATE include third_party)
set_target_properties(PumpkinSkills PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinSkills"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinSkills")
foreach(f mod.json skills.json skills.ini art/xp_bar_empty.png art/xp_bar_full.png)
    configure_file(examples/PumpkinSkills/${f} "${CMAKE_BINARY_DIR}/mods/PumpkinSkills/${f}" COPYONLY)
endforeach()

# PumkinSteps (content-only footsteps mod) -> build/mods/PumkinSteps/
file(GLOB_RECURSE PUMKINSTEPS_FILES RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/examples/PumkinSteps" "examples/PumkinSteps/*")
foreach(f ${PUMKINSTEPS_FILES})
    configure_file(examples/PumkinSteps/${f} "${CMAKE_BINARY_DIR}/mods/PumkinSteps/${f}" COPYONLY)
endforeach()

endif()  # examples

# PumpkinLoader.exe (installer, launcher, mod manager, console): menu-style window, finds the game through Steam, carries the loader files.
file(STRINGS VERSION PL_VERSION LIMIT_COUNT 1)
string(REPLACE "." "," PL_VERSION_COMMAS "${PL_VERSION}")
set(PL_HAVE_ART 0)
set(ART_DIR "${CMAKE_CURRENT_SOURCE_DIR}/installer/art")
if(EXISTS "${ART_DIR}/icon.ico" AND EXISTS "${ART_DIR}/logo.jpg" AND EXISTS "${ART_DIR}/wood.jpg")
    set(PL_HAVE_ART 1)  # local art made from your own screenshots (gitignored)
endif()
set(SRC "${CMAKE_CURRENT_SOURCE_DIR}")
set(BIN "${CMAKE_BINARY_DIR}")
configure_file(installer/installer_config.h.in "${CMAKE_BINARY_DIR}/installer_config.h" @ONLY)
configure_file(installer/installer.rc.in "${CMAKE_BINARY_DIR}/installer.rc" @ONLY)
add_executable(installer WIN32 installer/installer.cpp installer/settings_form.cpp "${CMAKE_BINARY_DIR}/installer.rc")
target_compile_options(installer PRIVATE /W4 /permissive- /utf-8)
target_include_directories(installer PRIVATE installer third_party "${CMAKE_BINARY_DIR}")
target_link_libraries(installer PRIVATE gdiplus shlwapi ole32 oleaut32 shell32 user32 advapi32 winhttp version)
target_link_options(installer PRIVATE /MANIFEST:NO)
set_target_properties(installer PROPERTIES OUTPUT_NAME "PumpkinLoader"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/app")  # own folder: PumpkinLoader.dll/.lib live in build/
add_dependencies(installer core luamodule)
set(INSTALLER_DEPS
    "${CMAKE_BINARY_DIR}/PumpkinLoader.dll" "${CMAKE_BINARY_DIR}/PumpkinLoader.Lua.dll"
    "${SRC}/third_party/fonts/LilitaOne-Regular.ttf" "${SRC}/installer/installer.manifest")
if(PL_HAVE_ART)
    list(APPEND INSTALLER_DEPS "${ART_DIR}/icon.ico" "${ART_DIR}/logo.jpg" "${ART_DIR}/wood.jpg")
endif()
set_source_files_properties("${CMAKE_BINARY_DIR}/installer.rc" PROPERTIES OBJECT_DEPENDS "${INSTALLER_DEPS}")
target_compile_definitions(core PRIVATE PL_VERSION_STR="${PL_VERSION}")
