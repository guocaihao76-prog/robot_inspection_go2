cmake_minimum_required(VERSION 3.16)
project(InspectionStorage LANGUAGES CXX)

find_package(SQLite3 3.8.7 REQUIRED)
find_package(Threads REQUIRED)

add_library(inspection_storage STATIC
    InspectionStore.cpp
    eplay_db/DatabaseHelper.cpp
    eplay_db/Sqlite3Client.cpp
)
target_compile_features(inspection_storage PUBLIC cxx_std_11)
target_include_directories(inspection_storage
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/eplay_db"
)
if(TARGET SQLite3::SQLite3)
    target_link_libraries(inspection_storage PRIVATE SQLite3::SQLite3)
else()
    target_link_libraries(inspection_storage PRIVATE SQLite::SQLite3)
endif()
target_link_libraries(inspection_storage PRIVATE Threads::Threads)
set_target_properties(inspection_storage PROPERTIES POSITION_INDEPENDENT_CODE ON)
