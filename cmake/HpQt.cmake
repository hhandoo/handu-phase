# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Finds Qt 6 for the UI (HP_BUILD_UI=ON) and checks the requested modules against the allow-list
# of docs/third-party.md#qt-module-policy. Included from the top-level CMakeLists.txt so that the
# imported Qt targets are visible in every directory (the UI and its tests).

include_guard(GLOBAL)

if(NOT WIN32)
    message(FATAL_ERROR "HP_BUILD_UI: the UI is built on Windows only in M2")
endif()

# Modules the UI requests, and the allow-list they are checked against.
set(HP_QT_MODULES Core Gui Widgets Quick)
set(HP_QT_TEST_MODULES Test)
set(HP_QT_ALLOWED_MODULES
    Core Gui Widgets Svg Qml QmlMeta QmlModels QmlWorkerScript Quick QuickWidgets QuickControls2
    QuickTemplates2 Test)
foreach(module IN LISTS HP_QT_MODULES HP_QT_TEST_MODULES)
    if(NOT module IN_LIST HP_QT_ALLOWED_MODULES)
        message(FATAL_ERROR "Qt module ${module} is not on the allow-list (docs/third-party.md)")
    endif()
endforeach()

set(_hp_qt_components ${HP_QT_MODULES})
if(HP_BUILD_TESTS)
    list(APPEND _hp_qt_components ${HP_QT_TEST_MODULES})
endif()
find_package(Qt6 6.5 REQUIRED COMPONENTS ${_hp_qt_components})
message(STATUS "handuPHASE UI: Qt ${Qt6_VERSION} from ${Qt6_DIR}")

