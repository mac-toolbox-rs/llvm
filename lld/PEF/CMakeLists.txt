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
  )
