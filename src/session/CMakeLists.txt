add_library(rt_meshtool_session STATIC
    converter.h
    session.cpp
    session.h
    status.h
    texts.cpp
    texts.h
    wardrobe.cpp
    worker.cpp
    worker.h
)
target_link_libraries(rt_meshtool_session PUBLIC rt_meshtool_core rt_meshtool_system)
