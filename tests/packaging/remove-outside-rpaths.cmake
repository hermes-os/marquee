# Runs marquee_remove_outside_rpaths() (cmake/BundleRunPaths.cmake) on BUNDLE,
# with the tools MARQUEE_OTOOL, MARQUEE_INSTALL_NAME_TOOL and MARQUEE_CODESIGN
# name: tests/packaging/bundle-run-paths-test.sh.
foreach(required BUNDLE SOURCE_DIR)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "remove-outside-rpaths.cmake needs -D${required}=...")
    endif()
endforeach()
include("${SOURCE_DIR}/cmake/BundleRunPaths.cmake")
marquee_remove_outside_rpaths("${BUNDLE}")
