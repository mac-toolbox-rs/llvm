set(LLVM_TARGET_DEFINITIONS Options.td)
llvm_tablegen(Options.inc -gen-opt-parser-defs)
add_public_tablegen_target(PEFOptionsTableGen)

add_lld_library(lldPEF
  Driver.cpp
  MacFile.cpp
  MemoryPlan.cpp
  Writer.cpp

  LINK_COMPONENTS
  BinaryFormat
  Object
  Option
  Support
  TargetParser

  LINK_LIBS
  lldCommon
  lldXCOFF

  DEPENDS
  PEFOptionsTableGen
  intrinsics_gen
  )
