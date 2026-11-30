# libopus 1.5.2 (BSD, third_party/opus/LICENSE): the voice chat's codec (runtime/host/voice_*.cpp).
# Encoder and decoder only, float build, plain C (no CPU-specific files, no neural extras). Sources were
# taken from the official release unchanged; the demo programs and the multistream API are not here.
function(melee_opus_library)
  if(TARGET port_opus)
    return()
  endif()
  set(opus "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../third_party/opus")
  file(GLOB opus_sources "${opus}/celt/*.c" "${opus}/silk/*.c" "${opus}/silk/float/*.c" "${opus}/src/*.c")
  add_library(port_opus STATIC ${opus_sources})
  target_include_directories(port_opus PUBLIC "${opus}/include"
    PRIVATE "${opus}" "${opus}/celt" "${opus}/silk" "${opus}/silk/float" "${opus}/src")
  target_compile_definitions(port_opus PRIVATE OPUS_BUILD USE_ALLOCA PACKAGE_VERSION="1.5.2" _CRT_SECURE_NO_WARNINGS)
  set_target_properties(port_opus PROPERTIES POSITION_INDEPENDENT_CODE ON)
  if(MSVC)
    target_compile_options(port_opus PRIVATE /W0)
  else()
    target_compile_options(port_opus PRIVATE -w)
    target_compile_definitions(port_opus PRIVATE HAVE_LRINTF HAVE_LRINT)
    target_link_libraries(port_opus PUBLIC m)
  endif()
endfunction()
