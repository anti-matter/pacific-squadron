cmake_minimum_required(VERSION 3.20)

# Release version: THE single source of truth for the whole project. Bump the
# three numbers here and nothing else -- cmake/version.h.in turns it into
# WW_VERSION_STRING for the splash screen, and the same value feeds the macOS
# bundle plist (CFBundleVersion / CFBundleShortVersionString). Format is
# major.minor.bugfix.
project(wwii_fighter
    VERSION 1.1.0
    DESCRIPTION "WWII-inspired 2D vertical-scrolling arcade shooter"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Warnings)
include(Sanitizers)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
find_package(SDL3 REQUIRED CONFIG)

add_library(third_party STATIC
    third_party/miniaudio/miniaudio_impl.c
    third_party/stb/stb_image_impl.c
    third_party/stb/stb_image_write_impl.c)
target_include_directories(third_party PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniaudio
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)
target_compile_features(third_party PUBLIC cxx_std_20)
if(UNIX)
    target_link_libraries(third_party PUBLIC m pthread dl)
elseif(WIN32)
    target_link_libraries(third_party PUBLIC ole32)
endif()
target_warnings_off(third_party)

add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# ---------------------------------------------------------------------------
# Core game logic (SDL-free, unit-testable)
# ---------------------------------------------------------------------------
add_library(gamecore STATIC
    src/core/Vec2.cpp
    src/core/Collision.cpp
    src/core/Rng.cpp
    src/game/GameData.cpp
    src/game/Game.cpp
    src/game/LevelScript.cpp
    src/game/Formation.cpp
    src/game/Movement.cpp
    src/game/Simulation.cpp)
target_include_directories(gamecore PUBLIC src)
target_link_libraries(gamecore PUBLIC nlohmann_json)
target_compile_features(gamecore PUBLIC cxx_std_20)
target_set_warnings(gamecore)

# ---------------------------------------------------------------------------
# Game executable
# ---------------------------------------------------------------------------
add_executable(pacific-squadron
    src/main.cpp
    src/app/Application.cpp
    src/graphics/Renderer.cpp
    src/graphics/BitmapFont.cpp
    src/graphics/ProceduralArt.cpp
    src/graphics/EnvironmentArt.cpp
    src/graphics/Environment.cpp
    src/audio/Audio.cpp
    src/audio/ProceduralSfx.cpp
    src/input/Input.cpp
    src/ui/Hud.cpp)
target_link_libraries(pacific-squadron PRIVATE
    gamecore third_party SDL3::SDL3 nlohmann_json)
target_compile_features(pacific-squadron PRIVATE cxx_std_20)
target_set_warnings_runtime(pacific-squadron)

# Pin the executable's x86 ISA level so the ELF's "x86 ISA needed" note stays
# within v2 (SSE4.2, 2008+) no matter which linker/build machine stamps it.
# The v1.0.1 release AppImage shipped needed: v2,v3,v4 (merged in from the
# bundled SDL3's used-note list by that build machine's toolchain), and glibc's
# loader refused to start it on CPUs without AVX ("CPU ISA level is lower than
# required"). The game's own code is baseline-only; -z x86-64-v2 is the
# widest level binutils reliably stamps (the x86-64-baseline flag crashes
# binutils 2.47's _bfd_x86_elf_merge_gnu_properties). Verify after building a
# release: readelf -n <exe> must show "x86 ISA needed: x86-64-baseline" or
# "...-v2" only. If a future compiler emits v3+ code, the link fails loudly
# here rather than shipping an unloadable binary.
target_link_options(pacific-squadron PRIVATE
    $<$<PLATFORM_ID:Linux>:-Wl,-z,x86-64-v2>)

# Build identity: git hash baked into the binary (debug startup log).
add_custom_target(buildinfo ALL
    COMMAND ${CMAKE_COMMAND}
        -DREPO_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -DBUILD_INFO_HEADER=${CMAKE_CURRENT_BINARY_DIR}/generated/buildinfo.h
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenVersion.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/generated/buildinfo.h
    COMMENT "Generating buildinfo.h")
add_dependencies(pacific-squadron buildinfo)
target_include_directories(pacific-squadron PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)

# Release version header (splash screen "Version x.y.z"). Guarded so a
# two-component VERSION can't silently ship as e.g. "1.0".
if(NOT PROJECT_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR
        "project VERSION must be major.minor.bugfix (got '${PROJECT_VERSION}')")
endif()
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/generated/version.h @ONLY)

# Declared before the asset copy below, which needs to know the bundle layout.
if(APPLE)
    option(PACIFIC_SQUADRON_MAC_BUNDLE "Package the executable as a macOS .app bundle" ON)
endif()

# Copy runtime assets so the game runs straight out of the build tree.
# cmake/CopyAssets.cmake copies only what the game loads (data, icons,
# optional sprite/tile overrides, splash.png) -- the source tree also holds
# multi-MB dev-only artwork that must not ship, and `cmake -E copy_directory`
# cannot exclude it. For a macOS .app the assets go into Contents/Resources
# (the idiomatic location, and what SDL_GetBasePath() reports); otherwise they
# land next to the executable.
if(APPLE AND PACIFIC_SQUADRON_MAC_BUNDLE)
    set(ASSET_DEST $<TARGET_BUNDLE_CONTENT_DIR:pacific-squadron>/Resources/assets)
else()
    set(ASSET_DEST $<TARGET_FILE_DIR:pacific-squadron>/assets)
endif()
add_custom_command(TARGET pacific-squadron POST_BUILD
    COMMAND ${CMAKE_COMMAND}
        -DCOPY_SRC=${CMAKE_CURRENT_SOURCE_DIR}/assets
        -DCOPY_DEST=${ASSET_DEST}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/CopyAssets.cmake
    COMMENT "Copying runtime assets")

# ---------------------------------------------------------------------------
# Application icon (assets/icons/ -- see tools/make_icons.py)
# ---------------------------------------------------------------------------
set(ICON_DIR ${CMAKE_CURRENT_SOURCE_DIR}/assets/icons)
set(GAME_ICO ${ICON_DIR}/pacific-squadron.ico)
set(GAME_ICNS ${ICON_DIR}/pacific-squadron.icns)

# Regenerate the whole pack from the master artwork: cmake --build . --target icons
# (opt-in maintenance task -- the generated icons are committed, so a normal
# build never needs Python or Pillow.)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    execute_process(COMMAND ${Python3_EXECUTABLE} -c "import numpy, PIL"
                    RESULT_VARIABLE _icons_py_ok OUTPUT_QUIET ERROR_QUIET)
    if(_icons_py_ok EQUAL 0)
        add_custom_target(icons
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/make_icons.py
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMENT "Regenerating icon pack from assets/app-icon-base.png"
            VERBATIM)
    else()
        message(STATUS "icons target skipped: python3 lacks Pillow/numpy "
                       "(pip install pillow numpy to enable)")
    endif()
endif()

if(WIN32)
    # Bake the .ico into the executable so Explorer/taskbar/Alt+Tab use it.
    # The path is configured absolute because windres resolves relative paths
    # against the build directory, not the .rc file's own directory.
    set(PACIFIC_SQUADRON_ICO ${GAME_ICO})
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/pacific-squadron.rc.in
                   ${CMAKE_CURRENT_BINARY_DIR}/pacific-squadron.rc @ONLY)
    target_sources(pacific-squadron PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/pacific-squadron.rc)
endif()

if(APPLE AND PACIFIC_SQUADRON_MAC_BUNDLE)
    # The dock icon comes from the bundle, not from SDL_SetWindowIcon, so the
    # .icns has to be a bundle resource. Default ON on macOS: assets resolve
    # via SDL_GetBasePath() (Contents/Resources), which is where the POST_BUILD
    # copy puts them, so running the .app from the build tree -- or from
    # Finder -- works. Disable with -DPACIFIC_SQUADRON_MAC_BUNDLE=OFF for a
    # bare executable.
    set_source_files_properties(${GAME_ICNS} TARGET_DIRECTORY pacific-squadron
        PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(pacific-squadron PRIVATE ${GAME_ICNS})
    set_target_properties(pacific-squadron PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_ICON_FILE pacific-squadron.icns
        MACOSX_BUNDLE_BUNDLE_NAME "Pacific Squadron"
        MACOSX_BUNDLE_GUI_IDENTIFIER com.pacificsquadron.game
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})

    # Ship SDL3 inside the .app so it runs on Macs without Homebrew. The
    # Homebrew dylib's install name is its absolute build-machine path;
    # cmake/BundleSDL.cmake copies it into Contents/Frameworks, repoints the
    # executable at @rpath (adding an @executable_path/../Frameworks rpath and
    # dropping Homebrew's), ships the zlib license, and re-signs ad-hoc.
    # Disable with -DPACIFIC_SQUADRON_BUNDLE_SDL=OFF to keep linking against the
    # system/Homebrew copy (smaller bundle, needs SDL3 installed).
    option(PACIFIC_SQUADRON_BUNDLE_SDL
           "Embed the SDL3 dylib in the macOS .app bundle" ON)
    get_target_property(SDL3_TARGET_TYPE SDL3::SDL3 TYPE)
    if(PACIFIC_SQUADRON_BUNDLE_SDL AND SDL3_TARGET_TYPE STREQUAL "SHARED_LIBRARY")
        add_custom_command(TARGET pacific-squadron POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                -DAPP_BUNDLE=$<TARGET_BUNDLE_DIR:pacific-squadron>
                -DSDL_LIB=$<TARGET_FILE:SDL3::SDL3>
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleSDL.cmake
            COMMENT "Bundling SDL3 into the .app")
    elseif(PACIFIC_SQUADRON_BUNDLE_SDL)
        message(STATUS "SDL bundling skipped: SDL3::SDL3 is not a shared "
                       "library (${SDL3_TARGET_TYPE})")
    endif()
endif()

# ---------------------------------------------------------------------------
# Install (Linux/Unix layout; icons registered with the hicolor theme)
# ---------------------------------------------------------------------------
if(APPLE AND PACIFIC_SQUADRON_MAC_BUNDLE)
    # A MACOSX_BUNDLE target needs a BUNDLE destination; `make install` drops
    # Pacific Squadron.app in the install prefix (e.g. /usr/local or /opt/homebrew).
    install(TARGETS pacific-squadron BUNDLE DESTINATION . RUNTIME DESTINATION bin)
else()
    install(TARGETS pacific-squadron RUNTIME DESTINATION bin)
endif()
if(UNIX AND NOT APPLE)
    # Runtime assets beside the installed binary's share dir so the .desktop
    # launcher works from any cwd (the app also probes <exe>/../share/...).
    # Dev reference sheets and the icon master are not needed at runtime.
    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/assets/
            DESTINATION share/pacific-squadron/assets
            PATTERN "P-38.png" EXCLUDE
            PATTERN "zero.png" EXCLUDE
            PATTERN "app-icon-base.png" EXCLUDE
            PATTERN "Pacific Squadron*" EXCLUDE)
    foreach(size 16 24 32 48 64 128 256 512 1024)
        install(FILES ${ICON_DIR}/pacific-squadron-${size}x${size}.png
                DESTINATION share/icons/hicolor/${size}x${size}/apps
                RENAME pacific-squadron.png)
    endforeach()
    install(FILES ${GAME_ICO} DESTINATION share/pacific-squadron)
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/pacific-squadron.desktop
            DESTINATION share/applications)
    # AppStream metainfo: repository/version/license/developer metadata read
    # by app centers and AppImage tooling. The file must be named after the
    # component id (reverse-DNS; underscores replace the GitHub hyphen).
    set(APPDATA_ID io.github.anti_matter.pacific_squadron)
    string(TIMESTAMP PS_APPDATA_DATE "%Y-%m-%d" UTC)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/${APPDATA_ID}.appdata.xml.in
                   ${CMAKE_CURRENT_BINARY_DIR}/${APPDATA_ID}.appdata.xml @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${APPDATA_ID}.appdata.xml
            DESTINATION share/metainfo)
    # Project license travels with the install tree (FHS: share/licenses).
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
            DESTINATION share/licenses/pacific-squadron RENAME copyright)

    # Ship SDL3 inside the install tree (mirrors the macOS embedding): the
    # real dylib is copied under its SONAME to <prefix>/lib/pacific-squadron
    # and the executable's install rpath becomes $ORIGIN-relative, so the
    # install tree -- and the zip/tarball and AppImage cut from it -- runs on
    # machines without SDL3. Disable with -DPACIFIC_SQUADRON_BUNDLE_SDL=OFF
    # to keep linking against the system copy.
    option(PACIFIC_SQUADRON_BUNDLE_SDL
           "Install the SDL3 shared library inside the install tree" ON)
    get_target_property(SDL3_TARGET_TYPE SDL3::SDL3 TYPE)
    if(PACIFIC_SQUADRON_BUNDLE_SDL AND SDL3_TARGET_TYPE STREQUAL "SHARED_LIBRARY")
        set_target_properties(pacific-squadron PROPERTIES
            INSTALL_RPATH "\$ORIGIN/../lib/pacific-squadron")
        install(CODE "set(SDL_LIB \"$<TARGET_FILE:SDL3::SDL3>\")")
        install(SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleSDLUnix.cmake)
    elseif(PACIFIC_SQUADRON_BUNDLE_SDL)
        message(STATUS "SDL bundling skipped: SDL3::SDL3 is not a shared "
                       "library (${SDL3_TARGET_TYPE})")
    endif()

    # Tiny installer for the zip/tarball (run from inside the extracted
    # package; see packaging/install.sh.in). Lives under the app's own share
    # dir so system installs are not polluted by it.
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/install.sh.in
                   ${CMAKE_CURRENT_BINARY_DIR}/install.sh @ONLY)
    install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/install.sh
            DESTINATION share/pacific-squadron)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
enable_testing()
add_executable(wwii_tests
    tests/test_main.cpp
    tests/test_movement.cpp
    tests/test_collision.cpp
    tests/test_weapons.cpp
    tests/test_formation.cpp
    tests/test_scoring.cpp
    tests/test_levelscript.cpp
    tests/test_boss.cpp
    tests/test_ground_scroll.cpp
    tests/test_coastline.cpp
    tests/test_compaction.cpp
    tests/test_data.cpp
    tests/test_input.cpp
    tests/test_sfx.cpp
    tests/test_menu.cpp
    tests/test_difficulty.cpp
    tests/test_powerups.cpp)
target_link_libraries(wwii_tests PRIVATE gamecore SDL3::SDL3)
target_sources(wwii_tests PRIVATE src/audio/ProceduralSfx.cpp src/input/Input.cpp)
target_set_warnings(wwii_tests)
add_test(NAME unit_tests COMMAND wwii_tests)

# ---------------------------------------------------------------------------
# Windows runtime DLLs: there is no rpath on Windows -- the loader only finds
# SDL3.dll when it sits beside the .exe. Copy it into the build dir so the
# game and the test runner start straight out of the build tree (mirrors the
# macOS embedding in BundleSDL.cmake and the Linux install-tree bundling in
# BundleSDLUnix.cmake), and ship it beside the installed binary.
# ---------------------------------------------------------------------------
if(WIN32)
    get_target_property(SDL3_TARGET_TYPE SDL3::SDL3 TYPE)
    if(SDL3_TARGET_TYPE STREQUAL "SHARED_LIBRARY")
        foreach(sdl_win_target pacific-squadron wwii_tests)
            add_custom_command(TARGET ${sdl_win_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:${sdl_win_target}>
                COMMENT "Copying SDL3.dll beside ${sdl_win_target}")
        endforeach()
        install(FILES $<TARGET_FILE:SDL3::SDL3> DESTINATION bin)
    endif()
endif()

# ---------------------------------------------------------------------------
# Distribution (Linux): zip/tarball via CPack, and a single-file AppImage.
# Both are cut from the same staged install tree (bin/, lib/, share/) and
# share the bundled-SDL3 + $ORIGIN-rpath setup above, so what you test is
# what users get. Build artifacts come from a Release build:
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
#   cpack -G "TGZ;ZIP" -C Release              # -> build/*.tar.gz and *.zip
#   cmake --build build --target appimage      # -> build/*.AppImage
# Publish both from an old-distro (or containerized) build: binaries only run
# on machines whose glibc is at least as new as the build machine's.
# ---------------------------------------------------------------------------
if(UNIX AND NOT APPLE)
    set(CPACK_PACKAGE_NAME "pacific-squadron")
    set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Fast-paced 2D WWII vertical-scrolling arcade shooter")
    set(CPACK_PACKAGE_FILE_NAME
        "pacific-squadron-${PROJECT_VERSION}-linux-${CMAKE_SYSTEM_PROCESSOR}")
    # Artifacts always land in the build dir, never in the cwd cpack runs from.
    set(CPACK_PACKAGE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    set(CPACK_GENERATOR "TGZ;ZIP")
    # The archive already wraps everything in a single top-level dir named
    # after the package; install.sh travels at share/pacific-squadron/
    # install.sh and locates that root three levels up (see packaging/
    # install.sh.in).
    set(CPACK_PACKAGING_INSTALL_PREFIX "/")
    # Archive-root README + SDL3 license. The TGZ/ZIP generators do NOT embed
    # CPACK_RESOURCE_FILE_* (installer-only), so stage a pkgroot/ dir and add
    # it to the archive root via CPACK_INSTALLED_DIRECTORIES.
    set(PS_PKG_ROOT ${CMAKE_CURRENT_BINARY_DIR}/pkgroot)
    file(MAKE_DIRECTORY ${PS_PKG_ROOT})
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/README-linux.txt.in
                   ${PS_PKG_ROOT}/README.txt @ONLY)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/licenses/LICENSE.SDL3.txt
                   ${PS_PKG_ROOT}/LICENSE.txt COPYONLY)
    # The project's own MIT license sits beside SDL's at the archive root.
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
                   ${PS_PKG_ROOT}/LICENSE.pacific-squadron.txt COPYONLY)
    set(CPACK_INSTALLED_DIRECTORIES "${PS_PKG_ROOT};/")
    include(CPack)

    # Optional override for the AppImage packer (script mode does not see the
    # build cache, so the found/configured path is forwarded explicitly).
    find_program(APPIMAGETOOL appimagetool)
    # Optional: pin the embedded runtime (AppImage/type2-runtime release
    # file) for offline builds; empty = appimagetool fetches the latest.
    set(APPIMAGE_RUNTIME "" CACHE FILEPATH
        "Local AppImage runtime file to embed (empty = tool default)")
    # Update information embedded in the AppImage (read by AppImageUpdate,
    # Gearlever, zypper's AppImage support ...). Default points at GitHub
    # releases of this repo; set to "" to embed nothing, or to any string
    # from the AppImage update-info spec (zsync|... forms included).
    set(APPIMAGE_UPDATE_INFO
        "gh-releases-zsync|anti-matter|pacific-squadron|latest|Pacific-Squadron-*${CMAKE_SYSTEM_PROCESSOR}.AppImage.zsync"
        CACHE STRING
        "AppImage update information string (empty = do not embed)")
    add_custom_target(appimage
        COMMAND ${CMAKE_COMMAND}
            -DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}
            -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/Pacific-Squadron-${PROJECT_VERSION}-${CMAKE_SYSTEM_PROCESSOR}.AppImage
            -DARCH=${CMAKE_SYSTEM_PROCESSOR}
            -DVERSION=${PROJECT_VERSION}
            -DAPPIMAGE_UPDATE_INFO=${APPIMAGE_UPDATE_INFO}
            -DAPPIMAGETOOL=${APPIMAGETOOL}
            -DAPPIMAGE_RUNTIME=${APPIMAGE_RUNTIME}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/MakeAppImage.cmake
        DEPENDS pacific-squadron
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        COMMENT "Building AppImage"
        VERBATIM)
endif()

# ---------------------------------------------------------------------------
# Distribution (Windows): a self-contained zip AND an NSIS installer, cut
# from the same staged install tree as the Linux packages (bin/ + share/).
# The executable is fully self-contained apart from the bundled SDL3.dll in
# bin/: the MinGW C++ runtime is statically linked, so no
# libstdc++/libgcc/libwinpthread DLLs travel with the game and double-click
# bin\pacific-squadron.exe just works. NSIS comes from Scoop
# (`scoop bucket add extras && scoop install nsis`). Artifacts come from a
# Release build:
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
#         -DCMAKE_PREFIX_PATH=<SDL3-devel>/x86_64-w64-mingw32
#   cmake --build build
#   cpack --config build/CPackConfig.cmake   # -> build/*.zip and *.exe
# ---------------------------------------------------------------------------
if(WIN32)
    # Bake the C++ runtime into the executable. Plain `-static` is the
    # mingw-w64 recipe: the driver appends -lwinpthread (needed by static
    # libstdc++) AFTER any -Wl,-Bstatic scoped earlier on the line, so a
    # narrowly-scoped -Bstatic cannot catch it. With -static, UCRT still
    # resolves to the system api-ms DLLs (there is no static UCRT) and
    # SDL3 stays dynamic (only its import library exists).
    # Skipped for sanitizer builds, which need the dynamic runtime.
    if(MINGW AND NOT WWII_ENABLE_SANITIZERS)
        target_link_options(pacific-squadron PRIVATE -static)
        # Release ships stripped; Debug keeps its symbols.
        target_link_options(pacific-squadron PRIVATE $<$<CONFIG:Release>:-s>)
    endif()

    # Runtime assets into the install tree (Application::init probes
    # <exe>/../share/pacific-squadron/assets); dev-only artwork excluded
    # exactly as in the Linux install above.
    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/assets/
            DESTINATION share/pacific-squadron/assets
            PATTERN "P-38.png" EXCLUDE
            PATTERN "zero.png" EXCLUDE
            PATTERN "app-icon-base.png" EXCLUDE
            PATTERN "Pacific Squadron*" EXCLUDE)

    set(CPACK_PACKAGE_NAME "Pacific-Squadron")
    set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
    set(CPACK_PACKAGE_VENDOR "anti-matter")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Fast-paced 2D WWII vertical-scrolling arcade shooter")
    set(CPACK_PACKAGE_HOMEPAGE_URL
        "https://github.com/anti-matter/pacific-squadron")
    set(CPACK_PACKAGE_FILE_NAME
        "Pacific-Squadron-${PROJECT_VERSION}-windows-x64")
    set(CPACK_PACKAGE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    set(CPACK_GENERATOR "ZIP;NSIS")

    # Archive-root README + licenses. Like TGZ/ZIP on Linux, the ZIP
    # generator ignores CPACK_RESOURCE_FILE_*, so they travel via a staged
    # pkgroot/ dir at the archive root.
    set(PS_PKG_ROOT ${CMAKE_CURRENT_BINARY_DIR}/pkgroot)
    file(MAKE_DIRECTORY ${PS_PKG_ROOT})
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/packaging/README-windows.txt.in
                   ${PS_PKG_ROOT}/README.txt @ONLY)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/licenses/LICENSE.SDL3.txt
                   ${PS_PKG_ROOT}/LICENSE.txt COPYONLY)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
                   ${PS_PKG_ROOT}/LICENSE.pacific-squadron.txt COPYONLY)
    set(CPACK_INSTALLED_DIRECTORIES "${PS_PKG_ROOT};/")

    # The NSIS license page shows one file: the project MIT license first,
    # then SDL3's zlib text.
    file(READ ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE _ps_license_mit)
    file(READ ${CMAKE_CURRENT_SOURCE_DIR}/licenses/LICENSE.SDL3.txt
         _ps_license_sdl)
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/LICENSE-windows-combined.txt
         "${_ps_license_mit}\nThe bundled SDL3 library carries its own "
         "zlib license:\n\n${_ps_license_sdl}")
    set(CPACK_RESOURCE_FILE_LICENSE
        ${CMAKE_CURRENT_BINARY_DIR}/LICENSE-windows-combined.txt)

    # NSIS installer: 64-bit Program Files, Start Menu + desktop shortcuts,
    # uninstall-before-install, an Add/Remove-Programs entry showing the
    # game icon, and a link to the project page.
    set(CPACK_NSIS_DISPLAY_NAME "Pacific Squadron")
    set(CPACK_NSIS_PACKAGE_NAME "Pacific Squadron")
    set(CPACK_NSIS_INSTALL_ROOT "$PROGRAMFILES64")
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "Pacific Squadron")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_URL_INFO_ABOUT
        "https://github.com/anti-matter/pacific-squadron")
    # Forward slashes survive CPackConfig.cmake escaping and NSIS accepts
    # them (the template quotes the path); TO_NATIVE_PATH would put bare
    # backslashes into the generated .cmake and break its parse.
    set(CPACK_NSIS_MUI_ICON "${GAME_ICO}")
    set(CPACK_NSIS_MUI_UNIICON "${GAME_ICO}")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\pacific-squadron.exe")
    # Start Menu shortcut; the path is relative to the install root.
    set(CPACK_PACKAGE_EXECUTABLES "bin/pacific-squadron" "Pacific Squadron")
    set(CPACK_NSIS_CREATE_ICONS_EXTRA
        "CreateShortCut '$DESKTOP\\\\Pacific Squadron.lnk' '$INSTDIR\\\\bin\\\\pacific-squadron.exe'")
    set(CPACK_NSIS_DELETE_ICONS_EXTRA
        "Delete '$DESKTOP\\\\Pacific Squadron.lnk'")
    include(CPack)
endif()
