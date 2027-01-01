# Writes the server build ID (the git commit, with "-dirty" and a hash of the
# diff for uncommitted changes) into a header, touching it only when the ID changes.
# Inputs: SOURCE_DIR, OUTPUT. The ES_SERVER_BUILD_ID environment variable, if
# set, overrides the git commit (for builds without a git checkout).
if(DEFINED ENV{ES_SERVER_BUILD_ID} AND NOT "$ENV{ES_SERVER_BUILD_ID}" STREQUAL "")
	set(BUILD_ID "$ENV{ES_SERVER_BUILD_ID}")
	set(RESULT 0)
else()
execute_process(
	COMMAND git -c safe.directory=* -C "${SOURCE_DIR}" describe --always --dirty --abbrev=40 --match=NeVeRmAtCh
	OUTPUT_VARIABLE BUILD_ID
	OUTPUT_STRIP_TRAILING_WHITESPACE
	ERROR_QUIET
	RESULT_VARIABLE RESULT)
endif()
# Two different sets of uncommitted changes must not share an ID: add a hash
# of the diff, plus the names of untracked files, to "-dirty". Untracked files
# alone (a new image, say) also count as uncommitted changes.
if(RESULT EQUAL 0)
	execute_process(
		COMMAND git -c safe.directory=* -C "${SOURCE_DIR}" ls-files --others --exclude-standard
		OUTPUT_VARIABLE UNTRACKED
		ERROR_QUIET)
	if(NOT UNTRACKED STREQUAL "" AND NOT BUILD_ID MATCHES "-dirty$")
		set(BUILD_ID "${BUILD_ID}-dirty")
	endif()
endif()
if(RESULT EQUAL 0 AND BUILD_ID MATCHES "-dirty$")
	execute_process(
		COMMAND git -c safe.directory=* -C "${SOURCE_DIR}" diff HEAD
		OUTPUT_VARIABLE DIFF
		ERROR_QUIET)
	string(SHA1 DIFF_HASH "${DIFF}${UNTRACKED}")
	string(SUBSTRING "${DIFF_HASH}" 0 12 DIFF_HASH)
	set(BUILD_ID "${BUILD_ID}-${DIFF_HASH}")
endif()
if(NOT RESULT EQUAL 0 OR BUILD_ID STREQUAL "")
	set(BUILD_ID "unknown")
endif()
set(CONTENT "#pragma once\n#define ES_SERVER_BUILD_ID \"${BUILD_ID}\"\n")
if(EXISTS "${OUTPUT}")
	file(READ "${OUTPUT}" OLD)
endif()
if(NOT "${OLD}" STREQUAL "${CONTENT}")
	file(WRITE "${OUTPUT}" "${CONTENT}")
endif()
