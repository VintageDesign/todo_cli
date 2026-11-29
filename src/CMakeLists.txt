include(FetchContent)
FetchContent_Declare(
  json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
FetchContent_MakeAvailable(json)

set(CURSES_NEED_WIDE TRUE)
find_package(Curses REQUIRED)
find_package(CURL REQUIRED)
find_package(ZLIB REQUIRED)

add_subdirectory(shared)
add_subdirectory(todo)
add_subdirectory(notion_term)
