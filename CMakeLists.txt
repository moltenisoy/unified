cmake_minimum_required(VERSION 3.20)
project(Unified VERSION 1.0.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# Un solo ejecutable: daemon + configurador + gestos + captura + recientes.
# Sin targets legacy (StageDaemon/StageConfig), sin tests ni GLOB: la lista de
# fuentes es explicita para que cualquier cambio sea visible en el diff.
# ---------------------------------------------------------------------------
add_executable(Unified WIN32
    src/main.cpp

    src/common/Config.cpp
    src/common/Ipc.cpp
    src/common/NativeSettings.cpp
    src/common/RamCounter.cpp
    src/common/Win32Util.cpp
    src/common/WindowEnumerator.cpp

    src/daemon/ActivationZones.cpp
    src/daemon/AltTabHook.cpp
    src/daemon/AnimationModel.cpp
    src/daemon/AutoModeController.cpp
    src/daemon/AutoModeLayout.cpp
    src/daemon/ForegroundTracker.cpp
    src/daemon/FrameMailboxModel.cpp
    src/daemon/GlobalHotkeys.cpp
    src/daemon/GraphicsDevice.cpp
    src/daemon/ImmersiveCarousel.cpp
    src/daemon/ThumbnailRenderer.cpp
    src/daemon/ThumbnailRendererDrawing.cpp
    src/daemon/ThumbnailWindow.cpp
    src/daemon/ThumbnailWindowInteraction.cpp
    src/daemon/ThumbnailWindowLayout.cpp
    src/daemon/TrayApp.cpp
    src/daemon/WgcCaptureSession.cpp
    src/daemon/WgcInterop.cpp
    src/daemon/WindowBatch.cpp

    src/configurator/ConfigDialog.cpp
    src/configurator/ConfigDialogDrawing.cpp
    src/configurator/ConfigDialogLayout.cpp
    src/configurator/ConfigDialogMessages.cpp
    src/configurator/ConfigDialogPage.cpp
    src/configurator/ConfigDialogProcesses.cpp
    src/configurator/ConfigDialogWindow.cpp

    src/gestures/GestureEngine.cpp
    src/gestures/Brightness.cpp

    src/capture/Captura.cpp

    src/recent/main.cpp
    src/recent/RecientesModule.cpp
    src/recent/RecientesGui.cpp

    resources/app.rc
    src/capture/hotkey.rc
)

target_compile_definitions(Unified PRIVATE
    UNIFIED_INTEGRATED
    CAPTURA_RECORDING_COMPAT
    _CRT_SECURE_NO_WARNINGS
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
)

target_include_directories(Unified PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/resources
    ${CMAKE_CURRENT_SOURCE_DIR}/src/gestures
    ${CMAKE_CURRENT_SOURCE_DIR}/src/capture
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recent
)

if(MSVC)
    target_compile_options(Unified PRIVATE
        /W3
        /permissive-
        /Zc:__cplusplus
        /utf-8
        /EHsc
        /guard:cf
    )
endif()

target_link_libraries(Unified PRIVATE
    advapi32
    dwmapi
    ole32
    psapi
    shell32
    user32
    d2d1
    dwrite
    dcomp
    dxgi
    d3d11
    d3dcompiler
    windowsapp
    runtimeobject
    uuid
    windowscodecs
    comctl32
    gdi32
    uxtheme
    comdlg32
    gdiplus
    oleaut32
    dxva2
    wbemuuid
    mfplat
    mfreadwrite
    mfuuid
    winmm
    wtsapi32
)

if(MSVC)
    target_link_options(Unified PRIVATE /MANIFEST:NO /GUARD:CF /CETCOMPAT)
endif()

set_target_properties(Unified PROPERTIES
    OUTPUT_NAME Unified
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Copia el ejecutable a la raiz para el flujo portable (doble clic, pruebas).
add_custom_command(TARGET Unified POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:Unified>
        ${CMAKE_CURRENT_SOURCE_DIR}/Unified.exe
    VERBATIM
)

install(TARGETS Unified RUNTIME DESTINATION .)
install(FILES README.md LICENSE DESTINATION .)
