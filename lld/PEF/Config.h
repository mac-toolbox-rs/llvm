//===- Config.h -------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLD_PEF_CONFIG_H
#define LLD_PEF_CONFIG_H

#include "../XCOFF/Config.h"
#include "../XCOFF/InputFiles.h"
#include "../XCOFF/Symbols.h"
#include "MemoryPlan.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"
#include <optional>
#include <string>
#include <vector>

namespace lld::pef {
using xcoff::InputCsect;
using xcoff::ObjFile;
using xcoff::OutKind;
using xcoff::Symbol;

// A symbol that a shared library (InterfaceLib, MathLib, ...) exports. The
// Code Fragment Manager binds it when the program starts.
struct ImportSym {
  std::string lib;
  std::string name;
  bool func = true;  // a function (its descriptor), or data
  bool weak = false; // the library may be missing at run time
  int index = -1;    // among the imports the program uses, in order of use
};

// What an imported lld::xcoff::Symbol stands for. A name that starts with
// "." is the code of a function: a call to it goes through glue.
struct ImportRef {
  ImportSym *sym = nullptr;
  bool code = false;
};

struct Config {
  std::string outputFile;
  std::string pefFile; // also write the bare PEF container here
  std::string mapFile; // write where each csect went here
  std::string debugFile; // write the symbols and the DWARF here, as XCOFF
  std::string entry = "main";
  std::string name;
  std::string creator = "????";
  std::string type = "APPL";
  std::vector<std::string> importFiles;
  std::vector<std::string> searchPaths;
  uint32_t sizeKB = 2048;           // the partition the program asks for
  bool sizeGiven = false;            // --size was given
  std::optional<uint32_t> minSizeKB; // the least it accepts: sizeKB if unset
  MemoryOptions memory;              // the C library's memory plan
  uint32_t stack = 0;                // the main thread's stack, 0: the default
  bool stackPaint = false;
  bool backgroundOnly = false;
  bool carbon = false;
  bool gc = true;
  bool verbose = false;
};

// The least stack that --stack accepts, and the heap that a program needs at
// the least, as the C library's start-up has them.
constexpr uint32_t minStack = 16 * 1024;
constexpr uint32_t minHeap = 32 * 1024;

struct Ctx {
  Config arg;
  llvm::StringMap<ImportSym *> exports; // every name the libraries export
  llvm::DenseMap<Symbol *, ImportRef> imports;
  std::vector<ImportSym *> used; // imports in order of first use

  // The constructor and destructor tables, as one csect: the descriptors of
  // the __sinit* functions, then those of the __sterm* functions.
  InputCsect *tables = nullptr;
  std::vector<Symbol *> inits, finis;
  // Csects named .fini_array... (picolibc's .fini_array_onexit: a pointer to
  // the descriptor of the function that runs the atexit list), placed right
  // after the tables as the destructor table's last words.
  std::vector<InputCsect *> finiTail;

  void reset() { *this = Ctx(); }
};

extern Ctx ctx;

void writeResult();
} // namespace lld::pef

#endif
