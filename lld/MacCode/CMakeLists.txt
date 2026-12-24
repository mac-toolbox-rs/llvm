set(LLVM_TARGET_DEFINITIONS Options.td)
llvm_tablegen(Options.inc -gen-opt-parser-defs)
add_public_tablegen_target(MacCodeOptionsTableGen)

add_lld_library(lldMacCode
  Driver.cpp

  LINK_COMPONENTS
  BinaryFormat
  Object
  Option
  Support

  LINK_LIBS
  lldCommon
  lldPEF

  DEPENDS
  MacCodeOptionsTableGen
  intrinsics_gen
  )
