add_library(room STATIC AutoOrder.cpp Changes.cpp QueueChanges.cpp QueueEdits.cpp Room.cpp SongSound.cpp Suggestions.cpp
                        Timeline.cpp)
target_include_directories(room PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(room PUBLIC core PRIVATE mix)
