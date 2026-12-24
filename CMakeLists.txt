cmake_minimum_required(VERSION 3.21)
project(FHI C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# VTE (GTK4) is built from source into ~/.local
list(APPEND CMAKE_PREFIX_PATH "$ENV{HOME}/.local")

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
pkg_check_modules(GIOUNIX REQUIRED IMPORTED_TARGET gio-unix-2.0)   # part of GLib: reading .desktop files
# VTE's GTK4 build is a separate package (libvte-2.91-gtk4-dev); plain "vte" is the old GTK2 one
pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
pkg_check_modules(VTE REQUIRED IMPORTED_TARGET vte-2.91-gtk4)

# Two ways to build:
#   - normal (CLion): the program runs from this folder and reads zsh/ and icons/ from here
#   - -DFHI_PACKAGE=ON (the .deb): data files are installed under <prefix>/share/fhi
option(FHI_PACKAGE "Build for installing (used by packaging/build-deb.sh)" OFF)
# For a desktop or distro where FHI is THE file manager and terminal: also installs what makes other
# programs use it without any setup. Off by default, or installing FHI would take both over anywhere.
option(FHI_SYSTEM_DEFAULT "Install FHI as the system's file manager and terminal" OFF)

if(FHI_PACKAGE)
	set(FHI_DATA_DIR "${CMAKE_INSTALL_PREFIX}/share/fhi")
else()
	# Put the finished program in the project folder, next to the sources, as "FHI"
	# (instead of inside the cmake-build-* folder)
	set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR})
	set(FHI_DATA_DIR "${CMAKE_SOURCE_DIR}")
endif()

add_executable(FHI main.c preview.c filetype.c gitinfo.c sshinfo.c theme.c llmcli.c tmuxinfo.c filecalls.c fileops.c archive.c thumb.c rename.c sedinfo.c editors.c apps.c links.c)
target_link_libraries(FHI PRIVATE PkgConfig::GTK4 PkgConfig::GIOUNIX PkgConfig::VTE PkgConfig::FONTCONFIG)

# Folders with the zsh startup files (the program tells zsh to read them via ZDOTDIR)
# and the window icon.
target_compile_definitions(FHI PRIVATE
	FHI_ZSH_DIR="${FHI_DATA_DIR}/zsh"
	FHI_ICON_DIR="${FHI_DATA_DIR}/icons"
	FHI_FONT_DIR="${FHI_DATA_DIR}/fonts"
	FHI_THEME_DIR="${FHI_DATA_DIR}/themes"
	FHI_APPS_DIR="${FHI_DATA_DIR}/apps"
	FHI_EDITORS_FILE="${FHI_DATA_DIR}/editors.ini"
	FHI_SYSTEM_FILES="${FHI_DATA_DIR}/system-files")

if(FHI_PACKAGE)
	include(GNUInstallDirs)
	install(TARGETS FHI RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
	install(DIRECTORY zsh/ DESTINATION share/fhi/zsh PATTERN ".zcompdump*" EXCLUDE)   # includes the dotfiles
	install(FILES icons/fhi.png DESTINATION share/fhi/icons)
	install(DIRECTORY fonts/ DESTINATION share/fhi/fonts)   # Nerd Font symbols (MIT)
	install(DIRECTORY themes/ DESTINATION share/fhi/themes)   # example / bundled themes
	install(DIRECTORY apps/ DESTINATION share/fhi/apps)   # terminal programs as default apps
	install(FILES editors.ini DESTINATION share/fhi)       # the text editors FHI knows
	install(FILES system-files DESTINATION share/fhi)      # what the "System files" row holds
	install(FILES icons/fhi.png DESTINATION share/icons/hicolor/256x256/apps)
	install(FILES packaging/dev.forcedev.myterm.desktop DESTINATION share/applications)
	if(FHI_SYSTEM_DEFAULT)
		# "Show in folder". Not named after the bus name: GNOME Files owns that file.
		configure_file(packaging/dev.forcedev.fhi.FileManager1.service.in
			dev.forcedev.fhi.FileManager1.service @ONLY)
		install(FILES "${CMAKE_CURRENT_BINARY_DIR}/dev.forcedev.fhi.FileManager1.service"
			DESTINATION share/dbus-1/services)
		# what opens folders, and what programs with Terminal=true are started in
		install(FILES packaging/mimeapps.list DESTINATION share/applications)
		install(PROGRAMS packaging/xdg-terminal-exec DESTINATION ${CMAKE_INSTALL_BINDIR})
	endif()
	install(FILES LICENSE DESTINATION share/doc/fhi RENAME copyright)
endif()
