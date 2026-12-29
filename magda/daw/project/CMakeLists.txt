# Project save/load and serialization helpers.

target_sources(magda_daw PRIVATE
    ProjectManager.cpp
    RecoverySession.cpp
    MediaCollector.cpp
    VersionHistory.cpp
    serialization/ProjectSerializer.cpp
    serialization/ProjectStore.cpp
    serialization/NativeProjectDocumentAdapter.cpp
    serialization/DawProjectXmlAdapter.cpp
    serialization/DawProjectValidator.cpp
    serialization/DawProjectArchive.cpp
    serialization/TrackSerializer.cpp
    serialization/ClipSerializer.cpp
    serialization/AutomationModSerializer.cpp
    serialization/JsonReader.cpp
    serialization/JsonWriter.cpp
    serialization/ProjectMigration.cpp
    # Headers (listed for IDE visibility)
    MarkerEditForm.hpp
    TimeSignatureEditForm.hpp
    ProjectInfo.hpp
    ProjectManager.hpp
    MediaCollector.hpp
    VersionHistory.hpp
    serialization/ProjectSerializer.hpp
    serialization/ProjectStore.hpp
    serialization/ProjectDocument.hpp
    serialization/NativeProjectDocumentAdapter.hpp
    serialization/DawProjectXmlAdapter.hpp
    serialization/DawProjectValidator.hpp
    serialization/DawProjectArchive.hpp
    serialization/JsonReader.hpp
    serialization/JsonWriter.hpp
    serialization/ProjectMigration.hpp
    serialization/AudioEventWireNames.hpp
    serialization/SerializationHelpers.hpp
)
