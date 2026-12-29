# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# POSIX platform layer: the project file-system layer (openat()-based, never follows links) with
# AtomicFile (temporary file, fsync, rename, fsync of the folder). Core libraries never include
# this code; the dependency only goes from the platform layer to core.

add_library(hp_platform_posix STATIC
    src/bundle_fs.cpp)
add_library(hp::platform_posix ALIAS hp_platform_posix)
target_link_libraries(hp_platform_posix PUBLIC hp::platform_api)
hp_target_defaults(hp_platform_posix)
set_target_properties(hp_platform_posix PROPERTIES FOLDER "platform")
