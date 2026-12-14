add_executable(mw2-testhost testhost.cpp)
target_link_libraries(mw2-testhost PRIVATE shell32 ole32 uuid)
