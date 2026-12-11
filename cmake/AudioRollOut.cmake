set(AUDIOROLL_OUT_DIR "${CMAKE_SOURCE_DIR}/out" CACHE PATH "Where AudioRoll copies macOS builds and packages")

# macOS: every build leaves a runnable copy of AudioRoll.app in out/ (without bundling Qt).
function(audioroll_copy_to_out target)
    if(NOT APPLE)
        return()
    endif()
    get_target_property(is_bundle ${target} MACOSX_BUNDLE)
    if(is_bundle)
        set(dest "${AUDIOROLL_OUT_DIR}/$<TARGET_BUNDLE_DIR_NAME:${target}>")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${AUDIOROLL_OUT_DIR}"
            COMMAND ${CMAKE_COMMAND} -E rm -rf "${dest}"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_BUNDLE_DIR:${target}>" "${dest}"
            VERBATIM)
    else()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${AUDIOROLL_OUT_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${target}>" "${AUDIOROLL_OUT_DIR}/"
            VERBATIM)
    endif()
endfunction()

# Redistributable macOS .zip with Qt bundled via macdeployqt.
function(audioroll_add_package_target)
    if(NOT APPLE)
        return()
    endif()
    set(zip_name "AudioRoll-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
    set(stage "${CMAKE_BINARY_DIR}/package/${zip_name}")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/package")

    find_program(deploy macdeployqt HINTS "${Qt6_DIR}/../../../bin")
    set(steps
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${stage}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_BUNDLE_DIR:AudioRoll>" "${stage}/AudioRoll.app")
    if(deploy)
        list(APPEND steps COMMAND "${deploy}" "${stage}/AudioRoll.app" "-qmldir=${CMAKE_SOURCE_DIR}/gui/qml")
    else()
        message(WARNING "macdeployqt not found; audioroll-package will fail")
        list(APPEND steps
            COMMAND ${CMAKE_COMMAND} -E echo "macdeployqt not found: set CMAKE_PREFIX_PATH to your Qt install"
            COMMAND ${CMAKE_COMMAND} -E false)
    endif()
    list(APPEND steps
        COMMAND ${CMAKE_COMMAND} -E make_directory "${AUDIOROLL_OUT_DIR}"
        COMMAND ${CMAKE_COMMAND} -E tar cf "${AUDIOROLL_OUT_DIR}/${zip_name}.zip" --format=zip -- "${zip_name}")
    add_custom_target(audioroll-package ${steps}
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/package"
        DEPENDS AudioRoll
        VERBATIM
        COMMENT "Packaging ${zip_name}.zip into ${AUDIOROLL_OUT_DIR}")
endfunction()
