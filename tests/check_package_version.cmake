# Read the current header at test time so stale incremental builds are detected.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../src/winframeless.h" version_line
     REGEX "^#define WINFRAMELESS_VERSION_STR ")
string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" PACKAGE_FIND_VERSION "${version_line}")
string(REGEX MATCH "^[0-9]+" PACKAGE_FIND_VERSION_MAJOR "${PACKAGE_FIND_VERSION}")
include("${VERSION_FILE}")
if(NOT PACKAGE_VERSION_COMPATIBLE OR NOT PACKAGE_VERSION_EXACT)
    message(FATAL_ERROR "Header version ${PACKAGE_FIND_VERSION} does not match package ${PACKAGE_VERSION}")
endif()
