# Copies the parts of a Python installation that an embedded interpreter needs:
#   <DEST>/Lib   standard library (without site-packages, tests, GUI toolkits and docs)
#   <DEST>/DLLs  extension modules (.pyd) the standard library imports
# Run as: cmake -DPY_HOME=<install dir> -DDEST=<target dir> -P BundlePython.cmake
if(NOT PY_HOME OR NOT DEST)
    message(FATAL_ERROR "BundlePython.cmake needs -DPY_HOME and -DDEST.")
endif()
if(NOT EXISTS "${PY_HOME}/Lib/os.py")
    message(FATAL_ERROR "No Python standard library found under ${PY_HOME}/Lib.")
endif()
file(MAKE_DIRECTORY "${DEST}")
file(COPY "${PY_HOME}/Lib" DESTINATION "${DEST}"
    PATTERN "site-packages" EXCLUDE
    PATTERN "__pycache__" EXCLUDE
    PATTERN "test" EXCLUDE
    PATTERN "tests" EXCLUDE
    PATTERN "idlelib" EXCLUDE
    PATTERN "tkinter" EXCLUDE
    PATTERN "turtledemo" EXCLUDE
    PATTERN "ensurepip" EXCLUDE
    PATTERN "lib2to3" EXCLUDE)
if(EXISTS "${PY_HOME}/DLLs")
    file(COPY "${PY_HOME}/DLLs" DESTINATION "${DEST}"
        PATTERN "*.lib" EXCLUDE
        PATTERN "tcl*" EXCLUDE
        PATTERN "tk*" EXCLUDE
        PATTERN "_tkinter*" EXCLUDE
        PATTERN "*_d.pyd" EXCLUDE)
endif()
