add_lld_library(lldMacCode
  Driver.cpp

  LINK_COMPONENTS
  BinaryFormat
  Object
  Support

  LINK_LIBS
  lldCommon
  lldPEF
  )
