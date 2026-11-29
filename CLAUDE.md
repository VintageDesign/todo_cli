# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Overview
Two ncurses TUIs written in C++17: `todo`, a minimal todo list, and `notion_term`, a read-only browser for the Notion page hierarchy. There is no test suite or lint config.

## Build & run
Requires ncurses and libcurl dev headers (`sudo apt install libncurses5-dev libncursesw5-dev libcurl4-openssl-dev`). nlohmann/json is pulled by CMake `FetchContent` in `src/CMakeLists.txt` (first configure needs network). Run from the repo root (the top-level `CMakeLists.txt` just adds `src/`):

    cmake -B build
    cmake --build build                    # binaries at build/bin/todo and build/bin/notion_term
    cmake --build build --target install   # installs both to CMAKE_INSTALL_PREFIX/bin (default /usr/local, may need sudo)

`src/CMakeLists.txt` holds the shared dependency setup (FetchContent, `find_package` for Curses with `CURSES_NEED_WIDE`, CURL, ZLIB) and adds three subdirectories, each with its own `CMakeLists.txt`. New `.cpp` files go in that directory's `target_sources`/`add_library`:
- `src/shared/`: static library `shared` (Notion client, config, `utils.h`, `todo_item.h`, `input_dialog`). It exports its include dir and link libraries as PUBLIC, so consumers just link `shared`.
- `src/todo/`: the `todo` executable.
- `src/notion_term/`: the `notion_term` executable.

Both programs link ncursesw and must call `setlocale(LC_ALL, "")` before `initscr()`. Without it, box borders draw as `lqqk` and UTF-8 text is garbled.

Running `todo` takes over the terminal and reads/writes the real `~/.todo/` directory. To avoid touching the user's lists, run with a throwaway home: `HOME=$(mktemp -d) ./build/bin/todo`. `notion_term` only reads `~/.todo/config` and makes read-only API calls. To drive either one non-interactively, use `tmux new -d` with `send-keys` and `capture-pane -p`.

## Architecture
### todo (`src/todo/`)
- `main.cpp` — ncurses setup and the single key-dispatch loop: each iteration redraws everything (`box` → `TabManager::drawTabs` → `TodoList::draw`) then blocks on `wgetch`. All keybindings live here; the help line listing them is hard-coded at the bottom of `TodoList::draw` and must be kept in sync.
- `TabManager` — owns `std::vector<std::unique_ptr<TodoList>>` and the `Config` (`config.h`, parsed from `~/.todo/config`). On construction, every regular file in `~/.todo/` becomes a tab in directory iteration order, except `config` and dotfiles: `*.notion` files become `NotionTodoList` (tab name = stem), everything else a file-backed `TodoList` (tab name = filename). If no tabs result it creates one named `List`.
- `TodoList` — one tab: items, selection, scroll offset, rendering. `load`/`save`/`addItem`/`toggleCompleted`/`deleteItem` are virtual. In the base class every mutation re-sorts (incomplete before completed) and immediately `save()`s; there is no explicit save step. A non-empty `error_message` replaces the dashed line under the title.
- `NotionTodoList` — subclass backed by a Notion page via `NotionClient` (libcurl + nlohmann/json, synchronous, Notion-Version `2022-06-28`). Each edit calls the API first and only mutates local `items` on success; failures go to `error_message`. `save()` is a no-op. Only top-level `to_do` blocks are synced; `TodoItem::id` holds the block ID.
### shared (`src/shared/`)
- `NotionClient` — see above. Requests use Notion-Version `2022-06-28`, except the page-markdown calls, which need `2026-03-11` (`request()` takes a version override). Don't move `searchPages()` to a newer version: database rows would report a `data_source_id` parent instead of `database_id`. Besides the todo calls it has `searchPages()` (paginated `POST /search` filtered to pages: every page shared with the integration, as `NotionNode`s with title, url and parent link), `getBlockParent()`, `trashPage()`, and `createPage()` (`POST /pages` with a `page_id` parent and a title; the body is serialized with UTF-8 errors replaced, since a plain `dump()` throws on invalid terminal input).
- `input_dialog` — `getInput()` modal text prompt (255-char buffer) drawn in a temporary window.
- `utils.h` — header-only `getHomeDir()` and `ensureDirectoryExists()` (creates `~/.todo`).

### notion_term (`src/notion_term/`)
- `NotionTree` — data model only (no ncurses, no UI state). `load()` calls `searchPages()` and builds the tree from parent links (`childToParent`, `parentToChildren`, `rootPages`):
  - Databases aren't shown: database rows, and every page nested under one, are dropped.
  - `block_id` parents (pages inside columns or toggles) are resolved by `resolveBlockParent()` climbing `getBlockParent()`, cached per load.
  - Pages whose parent is the workspace, or isn't shared, become roots.
  - Children are sorted case-insensitively by title.
  - A failed load keeps the old tree.
- `editPage()` (`page_editor.cpp`) — `e` on a page. It fetches the body with `NotionClient::getPageMarkdown` (Notion-flavored Markdown, `markdown_version=v2`), writes it to a temp `.md` file, and runs the editor through a callback: `Browser::runEditor` suspends curses and runs `$VISUAL`/`$EDITOR`/`vi`; if neither variable is set, a warning is shown at startup. If the editor exits 0 and the text changed (ignoring trailing whitespace), `replacePageMarkdown` replaces the whole body in one `PATCH /pages/{id}/markdown` (`replace_content`).
  - It doesn't send `allow_deleting_content`, so Notion rejects a save that drops a `<page>`/`<database>` tag rather than deleting the subpage.
  - Truncated pages (too large, or partly inaccessible: `<unknown>` placeholders) are refused.
  - Notion returns a line break inside a block as `<br/>`; `editPage` turns those into plain newlines before opening the editor (Notion reads a single newline back as the same break). Inside `<table>` they're left alone, since cells must stay on one line.
  - On failure the temp file is kept and its path shown.
  - Don't add comments or other HTML to the temp file: Notion saves unknown tags as literal text.
- `a` on a page — `Browser::createChild` prompts for a title (`getInput`; empty cancels) and calls `createPage` with the selected page as parent. Pages can't be created at the root: an internal integration can't create workspace-level pages. On success the page is added with `NotionTree::addPage` (sorted insert), the parent is expanded, the new page selected and opened in the editor (same flow as `e`; the status reads `Created "<title>" — <edit result>`). It doesn't reload, because `/search` lags behind page creation.
- `d` on a page — `Browser::deleteSelected` asks for confirmation in the status line (only `y`/`Y` proceeds, any other key cancels; the prompt counts the subpages that go with it), then calls `trashPage` (`PATCH /pages/{id}` with `archived: true`, so it's recoverable from Notion's trash and takes subpages with it). `NotionTree::removePage` drops the subtree locally and selection moves to the next sibling, else the previous one, else the parent.
- `main.cpp` — a `Browser` struct plus the key loop. `Browser` owns the `expanded` set (it survives reloads) and flattens the tree into visible rows. Selection is tracked by node ID, not index, so it survives expand, collapse and reload. The help line is the `kHelp` constant and must be kept in sync with the key switch.

## Persistence format
Each file tab is a plain-text file `~/.todo/<tab name>`, one item per line: `[ ] text` or `[x] text`. Lines without the `[?] ` prefix load as incomplete items; blank lines are skipped.

A Notion tab is `~/.todo/<tab name>.notion` whose first line is the page ID or URL (`NotionClient::parsePageId` normalises it). `~/.todo/config` holds `key=value` lines; currently only `notion_api_key` is read.

## Known quirks
- Deleting a tab (`x`) only removes it from memory — its file in `~/.todo/` is not deleted, so it reappears on next launch.
- Tab names are used directly as filenames with no sanitization. A plain list named `config` is hidden because that name is reserved.
- In notion_term, a page created with `a` can briefly vanish if you press `r` right away, until Notion's search index catches up.
- `TodoList()` default constructor (file `~/.todo/list`) is unused.
