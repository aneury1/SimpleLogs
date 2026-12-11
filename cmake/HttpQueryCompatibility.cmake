# The upstream 7.6.0 parser splits only on ';' and indexes a missing value.
# Build a corrected copy in the build tree; never modify the submodule checkout.
function(simplelogs_fix_legacy_query_parser target)
  set(original "${SIMPLE_SERVER_SOURCE}/shared/src/simple_server_utils.cpp")
  if(NOT EXISTS "${original}")
    return()
  endif()
  file(READ "${original}" content)
  string(FIND "${content}" "split_words(paramList, ';')" legacy)
  if(legacy EQUAL -1)
    return()
  endif()
  string(FIND "${content}" "StringMap parse_url_params(String url)" start)
  string(FIND "${content}" "url_data_type get_node_data_type_by_pattern" finish)
  if(start LESS 0 OR finish LESS start)
    message(FATAL_ERROR "Unsupported legacy simple_server query parser; update dependency or review cmake/HttpQueryCompatibility.cmake")
  endif()
  string(SUBSTRING "${content}" 0 ${start} prefix)
  string(SUBSTRING "${content}" ${finish} -1 suffix)
  set(replacement [=[StringMap parse_url_params(String url) {
    StringMap result;
    auto q = url.find('?');
    if (q == String::npos) return result;
    auto pos = q + 1;
    while (pos < url.size()) {
        auto end = url.find_first_of("&;", pos);
        if (end == String::npos) end = url.size();
        auto equal = url.find('=', pos);
        if (equal != String::npos && equal < end && equal > pos)
            result[url.substr(pos, equal - pos)] = url.substr(equal + 1, end - equal - 1);
        pos = end + 1;
    }
    return result;
}

]=])
  set(generated "${CMAKE_CURRENT_BINARY_DIR}/compat/simple_server_utils.cpp")
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/compat")
  file(WRITE "${generated}" "${prefix}${replacement}${suffix}")
  get_target_property(sources ${target} SOURCES)
  get_target_property(source_dir ${target} SOURCE_DIR)
  set(new_sources "")
  set(found FALSE)
  foreach(src IN LISTS sources)
    get_filename_component(absolute "${src}" ABSOLUTE BASE_DIR "${source_dir}")
    if(absolute STREQUAL original)
      list(APPEND new_sources "${generated}")
      set(found TRUE)
    else()
      list(APPEND new_sources "${absolute}")
    endif()
  endforeach()
  if(NOT found)
    message(FATAL_ERROR "Could not locate upstream utils source in ${target}")
  endif()
  set_property(TARGET ${target} PROPERTY SOURCES "${new_sources}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
  message(STATUS "SimpleLogs: patched legacy HTTP query parser in build tree")
endfunction()
