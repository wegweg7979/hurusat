cmake_minimum_required(VERSION 3.21)
# The DSP core and CLI build with the Makefile; this project is the window:
# a Qt6/QML app in src/gui over the same C core and the shared mmap file.
project(hurusat-gui VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The glue sources live in the huruverb repo. The container build mounts the
# parent directory (see bin/gui-build) and points this at the mounted copy;
# a host build falls back to the sibling path.
set(HURUVERB_GLUE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../huruverb/glue")
if(DEFINED ENV{HURUVERB_GLUE_DIR})
  set(HURUVERB_GLUE_DIR "$ENV{HURUVERB_GLUE_DIR}")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 Test)

add_library(hurusat_gui_core STATIC
  src/hurusat_dsp.c
  src/hurusat_models.c
  src/hurusat_presets.c
  src/hurusat_shared.c
  ${HURUVERB_GLUE_DIR}/glue_shared.c
  ${HURUVERB_GLUE_DIR}/glue_spectrum.c
  src/gui/satmodel.cpp src/gui/satmodel.h
  src/gui/satengine.cpp src/gui/satengine.h
  src/gui/theme.cpp src/gui/theme.h)
target_include_directories(hurusat_gui_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/gui ${CMAKE_CURRENT_SOURCE_DIR}/src ${HURUVERB_GLUE_DIR})
target_link_libraries(hurusat_gui_core PUBLIC Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 m)
target_compile_options(hurusat_gui_core PUBLIC -Wall -Wextra)
target_compile_definitions(hurusat_gui_core PUBLIC HURUSAT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

qt_add_executable(hurusat-gui src/gui/main.cpp)
target_link_libraries(hurusat-gui PRIVATE hurusat_gui_core)
target_compile_definitions(hurusat-gui PRIVATE HURUSAT_GUI_VERSION="${PROJECT_VERSION}")

set(qml_files Main.qml SatCanvas.qml BandPanel.qml Knob.qml SelectorKnob.qml)
set(qml_sources "")
foreach(qml IN LISTS qml_files)
  set_source_files_properties(src/gui/${qml} PROPERTIES QT_RESOURCE_ALIAS ${qml})
  list(APPEND qml_sources src/gui/${qml})
endforeach()
qt_add_qml_module(hurusat-gui
  URI HuruSat
  VERSION 1.0
  RESOURCE_PREFIX /qt/qml
  OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/qml/HuruSat
  QML_FILES ${qml_sources})

enable_testing()
add_executable(hurusat_gui_tests tests/gui_tests.cpp)
target_link_libraries(hurusat_gui_tests PRIVATE hurusat_gui_core Qt6::Test)
add_test(NAME hurusat_gui_tests COMMAND hurusat_gui_tests)
set_tests_properties(hurusat_gui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(hurusat_qml_wiring_tests tests/qml_wiring_tests.cpp)
target_link_libraries(hurusat_qml_wiring_tests PRIVATE hurusat_gui_core Qt6::Test Qt6::Quick)
target_compile_definitions(hurusat_qml_wiring_tests PRIVATE HURUSAT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME hurusat_qml_wiring_tests COMMAND hurusat_qml_wiring_tests)
set_tests_properties(hurusat_qml_wiring_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")