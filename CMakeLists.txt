cmake_minimum_required(VERSION 3.16)
project(DhcpServer CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include_directories(include)

# 1. Cautam bibliotecile externe
find_package(SQLite3 REQUIRED)   # baza de date (pachetul libsqlite3-dev)
find_package(Threads REQUIRED)   # thread-uri (pthread)

# 2. Serverul principal: toate fisierele din src/
file(GLOB SOURCES "src/*.cpp")
add_executable(dhcp_server ${SOURCES})
target_link_libraries(dhcp_server PRIVATE SQLite::SQLite3 Threads::Threads)

# 3. Programul de test pentru baza de date (fara main.cpp, fara retea)
#    Se construieste doar dupa ce exista fisierele lui.
if(EXISTS "${CMAKE_SOURCE_DIR}/tests/test_db.cpp" AND EXISTS "${CMAKE_SOURCE_DIR}/src/LeaseDatabase.cpp")
    add_executable(test_db tests/test_db.cpp src/LeaseDatabase.cpp)
    target_link_libraries(test_db PRIVATE SQLite::SQLite3 Threads::Threads)
endif()

# 4. Programul de test pentru LeaseManager (alegerea adreselor)
if(EXISTS "${CMAKE_SOURCE_DIR}/tests/test_lease_manager.cpp")
    add_executable(test_lease_manager tests/test_lease_manager.cpp src/LeaseManager.cpp src/LeaseDatabase.cpp)
    target_link_libraries(test_lease_manager PRIVATE SQLite::SQLite3 Threads::Threads)
endif()
