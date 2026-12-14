add_executable(mw2-testhost testhost.cpp)
target_link_libraries(mw2-testhost PRIVATE shell32 ole32 uuid)

# Unit-tests voor de gedeelde updater (src/common/updater.h): mw2-updater-test <fixture-map>
add_executable(mw2-updater-test updater_unit.cpp)
target_link_libraries(mw2-updater-test PRIVATE winhttp bcrypt)
