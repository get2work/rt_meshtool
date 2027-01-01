file(GLOB system_sources CONFIGURE_DEPENDS *.cpp *.h)
add_library(rt_meshtool_system STATIC ${system_sources})
target_include_directories(rt_meshtool_system PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(rt_meshtool_system PUBLIC rt_meshtool_core rt_meshtool_options advapi32)
find_package(LibArchive REQUIRED) # by vcpkg, static
# the module of cmake knows one library for all configurations, vcpkg has two with the same name
get_target_property(archive_library LibArchive::LibArchive IMPORTED_LOCATION)
string(REPLACE "/debug/lib/" "/lib/" archive_library "${archive_library}")
string(REPLACE "/lib/archive.lib" "/debug/lib/archive.lib" archive_library_debug "${archive_library}")
if(NOT EXISTS "${archive_library}" OR NOT EXISTS "${archive_library_debug}")
    message(FATAL_ERROR "the libarchive of vcpkg is not where it was expected")
endif()
set_target_properties(LibArchive::LibArchive PROPERTIES IMPORTED_GLOBAL ON IMPORTED_CONFIGURATIONS "RELEASE;DEBUG"
    IMPORTED_LOCATION_RELEASE "${archive_library}" IMPORTED_LOCATION_DEBUG "${archive_library_debug}")
target_link_libraries(rt_meshtool_system PRIVATE miniz LibArchive::LibArchive)
