add_executable(notion_term)

target_sources(notion_term PRIVATE main.cpp notion_tree.cpp)
target_link_libraries(notion_term PRIVATE shared)

install(TARGETS notion_term DESTINATION bin)
