add_executable(todo)

target_sources(todo PRIVATE main.cpp todo_list.cpp tab_manager.cpp
                            notion_todo_list.cpp)
target_link_libraries(todo PRIVATE shared)

install(TARGETS todo DESTINATION bin)
