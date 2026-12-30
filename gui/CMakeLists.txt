cmake_minimum_required(VERSION 3.25)
project(rpg_battle_map LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Dependencies ──────────────────────────────────────────────────────────────
find_package(OpenCV 4 REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter Development)

# pybind11 – installed in the rpg_map image (pip "pybind11[global]"); fetched as a
# fallback when the image predates that. v3 needs CMake ≥ 3.15, which retires the
# "compatibility with CMake < 3.10" deprecation warning v2.13 triggered.
set(PYBIND11_FINDPYTHON ON)   # use FindPython, not the removed FindPythonLibs (CMP0148)
find_package(pybind11 3.0 CONFIG QUIET)
include(FetchContent)
# Once populated, skip re-checking these deps for updates on every reconfigure. Without
# this, `cmake -S ...` re-fetches/re-checks-out pybind11 + nlohmann_json on EVERY run
# (even to the same pinned tag), and a fresh git checkout rewrites file mtimes even when
# content is unchanged — which makes the build think every header changed and forces a
# full rebuild every time, regardless of what actually changed in the project.
set(FETCHCONTENT_UPDATES_DISCONNECTED ON)
if(NOT pybind11_FOUND)
    FetchContent_Declare(
        pybind11
        GIT_REPOSITORY https://github.com/pybind/pybind11.git
        GIT_TAG        v3.0.1
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(pybind11)
endif()
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

# ── Python extension module ───────────────────────────────────────────────────
pybind11_add_module(rpg_battle_map
    rpg_bindings.cpp
    bind_types.cpp
    bind_combat_attack.cpp
    bind_combat_spells.cpp
    bind_combat_resources.cpp
    bind_combat_turn.cpp
    bind_combat_barbarian.cpp
    bind_combat_bard.cpp
    bind_combat_cleric.cpp
    bind_combat_druid.cpp
    bind_combat_fighter.cpp
    bind_combat_monk.cpp
    bind_combat_paladin.cpp
    bind_combat_ranger.cpp
    bind_combat_rogue.cpp
    bind_combat_sorcerer.cpp
    bind_combat_warlock.cpp
    bind_combat_wizard.cpp
    bind_combat_feats.cpp
    bind_combat_forecast.cpp
    bind_battle_map.cpp
    battle_map.cpp
    class_resources.cpp
    combat_visibility.cpp
    combat_movement.cpp
    combat_state.cpp
    combat_core.cpp
    combat_conditions.cpp
    combat_contested.cpp
    combat_reactions.cpp
    combat_barbarian.cpp
    combat_bard.cpp
    combat_cleric.cpp
    combat_druid.cpp
    combat_feats.cpp
    combat_fighter.cpp
    combat_monk.cpp
    combat_paladin.cpp
    combat_ranger.cpp
    combat_rogue.cpp
    combat_sorcerer.cpp
    combat_warlock.cpp
    combat_wizard.cpp
    combat_turn.cpp
    combat_npc_buffs.cpp
    combat_npc_riders.cpp
    combat_resources.cpp
    combat_spells.cpp
    combat_attack.cpp
    combat_forecast.cpp
    combat_forecast_turn.cpp
    combat_forecast_spell.cpp
    combat_serialization.cpp
    battle_map_serialization.cpp
    map_configs.cpp
    spell.cpp
)

target_include_directories(rpg_battle_map PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${OpenCV_INCLUDE_DIRS}
    ${nlohmann_json_SOURCE_DIR}/include
)

target_link_libraries(rpg_battle_map PRIVATE
    ${OpenCV_LIBS}
)

# ── Unit tests ───────────────────────────────────────────────────────────────
# Almost every suite is Python (tests/test_*.py) driving the compiled module.
#
# test_rules is the exception, and has to be: rules.hpp's free functions are not
# exposed to pybind11, so a Python test can only reach them through a CombatEngine
# — which is exactly what COMBAT_REFACTOR_PLAN.md's success criterion ("rules.hpp
# has direct unit tests that construct no CombatEngine and no BattleMap") rules
# out. It is a plain executable with no pybind11/OpenCV dependency; tests/test_rules.py
# runs it from build/ so it reports through tests/run_all_tests.py like the rest.
add_executable(test_rules test_rules.cpp)

target_include_directories(test_rules PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${nlohmann_json_SOURCE_DIR}/include
)

# ── Compiler warnings ─────────────────────────────────────────────────────────
if(MSVC)
    target_compile_options(rpg_battle_map PRIVATE /W4)
    target_compile_options(test_rules PRIVATE /W4)
else()
    target_compile_options(rpg_battle_map PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
    target_compile_options(test_rules PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

# ── Install: place the .so next to main.py ────────────────────────────────────
install(TARGETS rpg_battle_map
        LIBRARY DESTINATION ${CMAKE_CURRENT_SOURCE_DIR})
