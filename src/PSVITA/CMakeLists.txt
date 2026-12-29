cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "Vita toolchain")
  else()
    message(FATAL_ERROR "Set VITASDK to the VitaSDK installation")
  endif()
endif()

project(ge2rb_mission_vita C CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "GE2RB Mission Editor")
set(VITA_TITLEID "G2RB00001")
set(VITA_VERSION "00.26")
set(GE2RB_VITA_PACKAGE_DIR "/storage/emulated/0/GEB_TOOLS/GE2RBMission" CACHE PATH "Output directory")
set(GE2RB_INPUT_ROOT "/storage/emulated/0/Vita3K/ux0/app/PCSE00789" CACHE PATH "Read-only PCSE00789 tree")
get_filename_component(GE2RB_PROJECT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_program(GE2RB_HOST_PYTHON NAMES python3 python REQUIRED NO_CMAKE_FIND_ROOT_PATH)

add_custom_target(ge2rb_vita-data ALL
  COMMAND "${GE2RB_HOST_PYTHON}" -B "${GE2RB_PROJECT_ROOT}/tools/build_ge2rb_vita_data.py"
          --input-root "${GE2RB_INPUT_ROOT}" --output "${CMAKE_BINARY_DIR}/data"
  VERBATIM
)

add_executable(ge2rb_mission_vita
  main.c ui.c log.c keyboard.c storage.c project_format.c game_data.c audio.c bgm.c
  catalog.c enemy_db.c rb_format.c rb_game.c
  vendor/miniz/miniz.c vendor/miniz/miniz_tdef.c vendor/miniz/miniz_tinfl.c
)
target_include_directories(ge2rb_mission_vita PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/vendor/miniz")
target_compile_options(ge2rb_mission_vita PRIVATE -Os -g -ffunction-sections -fdata-sections -fno-strict-aliasing -Wall -Wextra -Wno-unused-function -Wno-unused-parameter)
target_link_options(ge2rb_mission_vita PRIVATE -Wl,--gc-sections)
target_link_libraries(ge2rb_mission_vita
  vitaGL vitashark mathneon SceShaccCgExt taihen_stub SceShaccCg_stub
  SceAppMgr_stub SceCommonDialog_stub SceCtrl_stub SceTouch_stub SceDisplay_stub
  SceGxm_stub SceKernelDmacMgr_stub SceLibKernel_stub
  ScePvf_stub SceIofilemgr_stub SceAudio_stub SceAtrac_stub SceSysmodule_stub
  m stdc++ supc++
)
set_target_properties(ge2rb_mission_vita PROPERTIES LINKER_LANGUAGE CXX)

# Installed-game mounts need the same extended homebrew permission as VitaShell.
vita_create_self(eboot.bin ge2rb_mission_vita UNSAFE)
vita_create_vpk(GE2RBMission.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
)

if(CMAKE_VERSION VERSION_LESS "3.20.0")
  set(VITA_VPK_TARGET GE2RBMission.vpk)
else()
  set(VITA_VPK_TARGET GE2RBMission.vpk-vpk)
endif()
add_custom_target(ge2rb_vita-package ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory "${GE2RB_VITA_PACKAGE_DIR}/data"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_BINARY_DIR}/GE2RBMission.vpk"
          "${GE2RB_VITA_PACKAGE_DIR}/GE2RBMission-${VITA_VERSION}.vpk"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_BINARY_DIR}/data/catalog.vcat"
          "${CMAKE_BINARY_DIR}/data/maps.vmap"
          "${CMAKE_BINARY_DIR}/data/resources.vdb"
          "${CMAKE_BINARY_DIR}/data/enemies.vdb"
          "${CMAKE_BINARY_DIR}/data/controls.vbtn"
          "${CMAKE_BINARY_DIR}/data/icons.vdb"
          "${GE2RB_VITA_PACKAGE_DIR}/data/"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/../../README.md"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../changelog.md"
          "${GE2RB_VITA_PACKAGE_DIR}/"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${GE2RB_VITA_PACKAGE_DIR}/docs/images"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/images/gameplay-01.png"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/images/gameplay-02.png"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/images/gameplay-03.png"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/images/gameplay-04.png"
          "${GE2RB_VITA_PACKAGE_DIR}/docs/images/"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${GE2RB_VITA_PACKAGE_DIR}/research/PSVITA"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/../../research/PSVITA/README.md"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../research/PSVITA/PATCHES.md"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../research/PSVITA/STATUS.md"
          "${GE2RB_VITA_PACKAGE_DIR}/research/PSVITA/"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/../../AGENT.md"
          "${GE2RB_VITA_PACKAGE_DIR}/AGENT.md"
  DEPENDS ${VITA_VPK_TARGET} ge2rb_vita-data
  VERBATIM
)
