# Regenerate the GUI font with mkfont and compare it with the committed file.
file(MAKE_DIRECTORY ${WORK})
execute_process(COMMAND ${MKFONT} ${WORK}/DESK.FNT RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "mkfont failed (${rc})")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${WORK}/DESK.FNT ${COMMITTED}
                RESULT_VARIABLE diff)
if(NOT diff EQUAL 0)
    message(FATAL_ERROR "programs/desk/DESK.FNT is stale: regenerate it with "
                        "`mkfont programs/desk/DESK.FNT`")
endif()
