# miniz 3.1.2, commit 77d0dce8627735138c51770d1799a1ef48f2117d. all files but this one and miniz_export.h are as they are there
add_library(miniz STATIC miniz.c miniz_tdef.c miniz_tinfl.c miniz_zip.c)
target_include_directories(miniz SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# it opens no files itself and does not ask for the time
target_compile_definitions(miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_compile_options(miniz PRIVATE /W0)
set_target_properties(miniz PROPERTIES FOLDER external)
