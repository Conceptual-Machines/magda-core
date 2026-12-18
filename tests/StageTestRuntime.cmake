# Copies a test executable's runtime beside it (#3718): FILES into DEST, the contents of DIRS
# into DEST and those of FAUST_DIRS into DEST/faustlibraries. Each list is '|'-separated.
# The test executables share DEST and link in parallel; on Windows two writers of one DLL fail.
file(LOCK "${DEST}/.runtime.lock" GUARD PROCESS TIMEOUT 600)

foreach(_var FILES DIRS FAUST_DIRS)
    string(REPLACE "|" ";" ${_var} "${${_var}}")
    list(FILTER ${_var} EXCLUDE REGEX "^$")
endforeach()

foreach(_file IN LISTS FILES)
    get_filename_component(_name "${_file}" NAME)
    file(COPY_FILE "${_file}" "${DEST}/${_name}" ONLY_IF_DIFFERENT)
endforeach()
foreach(_dir IN LISTS DIRS)
    file(COPY "${_dir}/" DESTINATION "${DEST}")
endforeach()
foreach(_dir IN LISTS FAUST_DIRS)
    file(COPY "${_dir}/" DESTINATION "${DEST}/faustlibraries")
endforeach()
