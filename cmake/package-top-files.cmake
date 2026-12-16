# CPack pre-build script: moves LICENSE and NOTICE from the documentation
# folder to the top folder of the package, next to bin/ (see CMakeLists.txt).
# CPACK_TEMPORARY_DIRECTORY is the package's top folder at this point.
foreach(name LICENSE NOTICE)
    set(from "${CPACK_TEMPORARY_DIRECTORY}/${CPACK_GITZ_DOCDIR}/${name}")
    if(NOT EXISTS "${from}")
        message(FATAL_ERROR "gitz packaging: ${from} is missing")
    endif()
    file(RENAME "${from}" "${CPACK_TEMPORARY_DIRECTORY}/${name}")
endforeach()
