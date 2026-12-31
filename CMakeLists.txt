cmake_minimum_required(VERSION 3.21)
# The one place the version is written: the binary says it for `gsd
# --version`, and a release is tagged v<this>.
project(gsd VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Sql Test)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB gsd_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM gsd_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(gsd_core STATIC ${gsd_sources})
target_include_directories(gsd_core PUBLIC src)
target_link_libraries(gsd_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Sql OpenSSL::Crypto)
target_compile_options(gsd_core PUBLIC -Wall -Wextra)

add_executable(gsd src/main.cpp src/resources.qrc)
target_link_libraries(gsd PRIVATE gsd_core)
target_compile_definitions(gsd PRIVATE GSD_VERSION="${PROJECT_VERSION}")

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(gsd_tests tests/gsd_tests.cpp src/resources.qrc)
target_link_libraries(gsd_tests PRIVATE gsd_core Qt6::Test)
add_test(NAME gsd_tests COMMAND gsd_tests)
set_tests_properties(gsd_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The binary says the version above, and says it with no display to ask:
# a packager's build has none.
add_test(NAME gsd_version COMMAND gsd --version)
set_tests_properties(gsd_version PROPERTIES
  PASS_REGULAR_EXPRESSION "^gsd ${PROJECT_VERSION}\n$"
  ENVIRONMENT "QT_QPA_PLATFORM=wayland;WAYLAND_DISPLAY=;DISPLAY=")

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS gsd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/gsd.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/gsd.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES share/com.gsdtaskmanager.gsd.policy DESTINATION ${CMAKE_INSTALL_DATADIR}/polkit-1/actions)
install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/gsd)
