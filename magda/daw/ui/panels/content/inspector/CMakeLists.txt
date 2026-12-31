target_sources(magda_daw_app PRIVATE
    ArticulationsSection.cpp
    TrackInspector.cpp
    MasterInspectorView.cpp
    NoteInspector.cpp
    AutomationClipInspector.cpp
    AutomationPointInspector.cpp
    DeviceInspector.cpp
    InspectorFactory.cpp
    InspectorSectionMenu.cpp
    InspectorContainer.cpp
    ModulationSection.cpp
    ArticulationsSection.hpp
    BaseInspector.hpp
    TrackInspector.hpp
    ClipInspector.hpp
    NoteInspector.hpp
    AutomationPointInspector.hpp
    DeviceInspector.hpp
    InspectorFactory.hpp
    InspectorSectionMenu.hpp
    InspectorContainer.hpp
    ModulationSection.hpp
)

add_subdirectory(clip)
