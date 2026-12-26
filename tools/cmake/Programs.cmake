# Programs.cmake - compile and link the disk programs declared in
# programs/catalog.txt.
#
# This used to be nine near-identical shell scripts, one per program, executed by
# the disk target. They were the only thing in the build that needed a POSIX shell,
# and because each was a single opaque command the build could not tell a stale
# program from a fresh one -- `ninja disk` recompiled all nine every time and a
# changed header rebuilt nothing at all.
#
# Now each source is its own compile step with a real depfile, so touching
# venture.h rebuilds venture.o and nothing else, and the whole thing runs anywhere
# CMake and cc65 do.
#
# Requires mfc_read_catalog() to have run. Call mfc_add_catalog_programs() once; it
# defines a <entry>_prg target per built entry and returns their names.

# Read the load address out of an ld65 config's STARTADDRESS default.
#
# Taking it from the config rather than hardcoding $0800 is the point: the two-byte
# header and the link have to agree, and a .PRG whose header disagrees loads to the
# wrong place and crashes on launch with nothing to show why.
function(_mfc_load_address config out_var)
    file(READ "${config}" _text)
    if(NOT _text MATCHES "STARTADDRESS:[ \t]*default[ \t]*=[ \t]*\\$([0-9A-Fa-f]+)")
        message(FATAL_ERROR
            "${config} has no 'STARTADDRESS: default = $xxxx', so the .PRG load "
            "header cannot be derived from it.")
    endif()
    set(${out_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

# The .PRG name is the entry's `program` source: EDIT.PRG, CHESS.PRG, and so on.
function(_mfc_program_filename entry out_var)
    foreach(_spec IN LISTS MFC_CAT_${entry}_FILES)
        string(REPLACE "|" ";" _parts "${_spec}")
        list(GET _parts 2 _kind)
        if(_kind STREQUAL "program")
            list(GET _parts 0 _src)
            set(${out_var} "${_src}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    message(FATAL_ERROR "catalog [${entry}]: has a build recipe but no 'program' line")
endfunction()

# Which host tool turns a `generate` input into C, by its extension: a Scott Adams
# database (.dat) goes through dat2c, sprite and glyph art (.art) through spr2c.
# The test blobs in BuildKernel.cmake take an .art directly (their ART argument).
function(mfc_generator_for input out_var)
    get_filename_component(_ext "${input}" LAST_EXT)
    if(_ext STREQUAL ".dat")
        set(${out_var} dat2c PARENT_SCOPE)
    elseif(_ext STREQUAL ".art")
        set(${out_var} spr2c PARENT_SCOPE)
    else()
        message(FATAL_ERROR
            "no generator for '${input}': 'generate' takes a .dat (dat2c) or .art (spr2c)")
    endif()
endfunction()

function(mfc_add_catalog_program entry out_target)
    set(_dir    "${MFC_CAT_${entry}_DIR}")
    set(_srcdir "${CMAKE_SOURCE_DIR}/${_dir}")
    # Per ENTRY, not per directory. programs/scottfree backs twelve entries that
    # share scott.c, glue.s and scott.cfg, so a directory-keyed object path would
    # have twelve link steps writing one scott.o.
    set(_outdir "${CMAKE_BINARY_DIR}/${_dir}/${entry}")
    set(_config "${_srcdir}/${MFC_CAT_${entry}_CONFIG}")

    if(NOT EXISTS "${_config}")
        message(FATAL_ERROR "catalog [${entry}]: config '${_config}' does not exist")
    endif()
    # Relinking on a changed layout is not enough -- the load address is read at
    # configure time, so editing the config has to re-run cmake.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_config}")
    _mfc_load_address("${_config}" _load)
    _mfc_program_filename("${entry}" _prgname)

    # Every object gets an explicit home in the build tree. mfc_cc65_object()
    # places the intermediates too; see Cc65Compile.cmake.
    file(MAKE_DIRECTORY "${_outdir}")

    # A `generate` entry runs a host tool over a data file to produce one more C
    # source. The generated file lands in the entry's own build directory, so the
    # twelve adventures do not share a game_data.c the way they once shared one in
    # the source tree -- building a second game overwrote the first's.
    set(_gen_srcs "")
    if(MFC_CAT_${entry}_GEN_IN)
        set(_gen_out "${_outdir}/${MFC_CAT_${entry}_GEN_OUT}")
        mfc_generator_for("${MFC_CAT_${entry}_GEN_IN}" _gen_tool)
        add_custom_command(
            OUTPUT ${_gen_out}
            COMMAND ${_gen_tool} ${_srcdir}/${MFC_CAT_${entry}_GEN_IN} ${_gen_out}
            DEPENDS ${_gen_tool} ${_srcdir}/${MFC_CAT_${entry}_GEN_IN}
            COMMENT "${_gen_tool} ${_dir}/${MFC_CAT_${entry}_GEN_IN}"
            VERBATIM
        )
        list(APPEND _gen_srcs ${_gen_out})
    endif()

    set(_objs "")
    set(_seen "")
    foreach(_src IN LISTS MFC_CAT_${entry}_SOURCES)
        get_filename_component(_base "${_src}" NAME_WE)
        # Two sources with the same stem would compile to the same object and the
        # second would silently overwrite the first.
        if(_base IN_LIST _seen)
            message(FATAL_ERROR
                "catalog [${entry}]: two sources are both named '${_base}', so one "
                "object file would overwrite the other. Rename one.")
        endif()
        list(APPEND _seen "${_base}")

        set(_obj "${_outdir}/${_base}.o")
        get_filename_component(_abs "${_srcdir}/${_src}" ABSOLUTE)
        if(MFC_CAT_${entry}_INCLUDE)
            mfc_cc65_object(${_obj} SOURCE ${_abs}
                            INCLUDE "${_srcdir}/${MFC_CAT_${entry}_INCLUDE}")
        else()
            mfc_cc65_object(${_obj} SOURCE ${_abs})
        endif()
        list(APPEND _objs ${_obj})
    endforeach()

    foreach(_src IN LISTS _gen_srcs)
        get_filename_component(_base "${_src}" NAME_WE)
        if(_base IN_LIST _seen)
            message(FATAL_ERROR
                "catalog [${entry}]: the generated source '${_base}' collides with "
                "a declared source of the same name. Rename one.")
        endif()
        list(APPEND _seen "${_base}")
        set(_obj "${_outdir}/${_base}.o")
        if(MFC_CAT_${entry}_INCLUDE)
            mfc_cc65_object(${_obj} SOURCE ${_src}
                            INCLUDE "${_srcdir}/${MFC_CAT_${entry}_INCLUDE}")
        else()
            mfc_cc65_object(${_obj} SOURCE ${_src})
        endif()
        list(APPEND _objs ${_obj})
    endforeach()

    # The libraries go after the objects, libmfcglue last: ld65 consults a library
    # only for symbols still undefined, so anything the program declares itself wins
    # (see GlueLibrary).
    set(_bin "${_outdir}/${entry}.bin")
    add_custom_command(
        OUTPUT ${_bin}
        COMMAND cl65 -t none -C ${_config} ${_objs} ${MFC_GUI_LIB} ${MFC_GLUE_LIB} -o ${_bin}
        DEPENDS ${_objs} ${_config} ${MFC_GUI_LIB} ${MFC_GLUE_LIB}
        COMMENT "ld65 ${_dir}/${entry}.bin"
        VERBATIM
    )

    set(_prg "${_outdir}/${_prgname}")
    add_custom_command(
        OUTPUT ${_prg}
        COMMAND mkprg ${_load} ${_bin} ${_prg}
        DEPENDS ${_bin} mkprg
        COMMENT "PRG ${_dir}/${_prgname}"
        VERBATIM
    )

    add_custom_target(${entry}_prg DEPENDS ${_prg})
    set(${out_target} ${entry}_prg PARENT_SCOPE)
endfunction()

# Define a target for every catalog entry carrying a build recipe.
function(mfc_add_catalog_programs out_targets)
    set(_targets "")
    foreach(_entry IN LISTS MFC_CAT_NAMES)
        if(MFC_CAT_${_entry}_CONFIG)
            mfc_add_catalog_program(${_entry} _t)
            list(APPEND _targets ${_t})
        endif()
    endforeach()
    set(${out_targets} "${_targets}" PARENT_SCOPE)
endfunction()
