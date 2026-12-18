cmake_minimum_required(VERSION 3.20)
project(external_ping_pkg LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Consumes the standalone installed ccc Core SDK (zero monorepo coupling!)
find_package(ccc REQUIRED)

ccc_add_contract(ping contracts/ping.idl)

ccc_add_plugin(ping_node
    SOURCES src/ping_node.cpp
    CONTRACTS ping
)
