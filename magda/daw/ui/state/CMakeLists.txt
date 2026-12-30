# TimelineController is part of the magda_daw library because tests
# depend on it; the headers go to both the lib (for tests) and the app.

target_sources(magda_daw PRIVATE
    TimelineController.cpp
    TimelineState.hpp
    TimelineEvents.hpp
    TimelineController.hpp
    KeyMappingStore.cpp
    KeyMappingStore.hpp
    EditToolKeys.cpp
    EditToolKeys.hpp
    ModeContent.cpp
    ModeContent.hpp
    TrackRowExtensions.cpp
    TrackRowExtensions.hpp
    RackViewExtensions.cpp
    RackViewExtensions.hpp
    TransportExtensions.cpp
    TransportExtensions.hpp
    TrackDecorations.cpp
    TrackDecorations.hpp
    DrawerLaneExtensions.cpp
    DrawerLaneExtensions.hpp
    ExpandedFaceplate.cpp
    ExpandedFaceplate.hpp
)
