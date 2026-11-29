add_library(shared STATIC notion_client.cpp config.cpp input_dialog.cpp)

target_include_directories(shared PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                                         ${CURSES_INCLUDE_DIR})
target_link_libraries(shared PUBLIC ${CURSES_LIBRARIES} CURL::libcurl
                                    ZLIB::ZLIB nlohmann_json::nlohmann_json)
