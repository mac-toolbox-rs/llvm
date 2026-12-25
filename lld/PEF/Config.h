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
#include "llvm/Support/FileSystem.h"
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
  std::string pefFile;   // also write the bare PEF container here
  std::string mapFile;   // write where each csect went here
  std::string debugFile; // write the symbols and the DWARF here, as XCOFF
  std::string entry = "main";
  bool shared = false;                  // --shared: a library or plug-in
  std::vector<std::string> exportNames; // --export
  std::string pluginHost;               // --plugin-host: an import index
  std::string fragmentName;             // the library that the program is
  std::string name; // these three in Mac OS Roman
  std::string creator = "????";
  std::string type = "APPL";
  std::vector<std::string> importFiles; // the first that has a name counts
  std::vector<std::string> searchPaths;
  uint32_t sizeKB = 2048;            // the partition the program asks for
  bool sizeGiven = false;            // --size was given
  std::optional<uint32_t> minSizeKB; // the least it accepts: sizeKB if unset
  MemoryOptions memory;              // the C library's memory plan
  uint32_t stack = 0;                // the main thread's stack, 0: the default
  bool stackPaint = false;
  std::optional<bool> mainTask; // --main-task, --no-main-task; else markLive
  uint32_t segmentSize = 0;               // --segment-size in bytes, 0: none
  std::vector<std::string> residentGlobs; // --resident
  std::string segmentOrder;               // --segment-order: a file
  bool segmentTrace = false;              // --segment-trace
  bool backgroundOnly = false;
  bool carbon = false;
  bool gc = true;
  bool verbose = false;
};

// The least stack that --stack accepts, and the heap that a program needs at
// the least, as the C library's start-up has them.
constexpr uint32_t minStack = 16 * 1024;
constexpr uint32_t minHeap = 32 * 1024;

// The C library's side of segments (its segment.c): the routine that a stub
// jumps to, and the structure through which it finds the segments.
constexpr llvm::StringLiteral segmentFaultName = "__mac_segment_fault";
constexpr llvm::StringLiteral segmentConfigName = "__mac_segment_config";

struct Ctx {
  Config arg;
  llvm::StringMap<ImportSym *> exports; // every name the libraries export
  llvm::DenseMap<Symbol *, ImportRef> imports;
  std::vector<ImportSym *> used; // imports in order of first use

  // The constructor and destructor tables, in the data section in this
  // order: the .preinit_array csects, the constructor table, the destructor
  // table. An entry is either a pointer that the linker writes, to the
  // descriptor of a __sinit* or __sterm* function, or a csect named
  // .preinit_array..., .init_array... or .fini_array... that holds pointers
  // itself (picolibc's .fini_array_onexit: the function that runs the
  // atexit list). tableParts holds the pieces in order, from tables, the
  // linker's first csect, from which the table symbols are defined; the
  // linker's entries are in linker-made csects, whose descriptors
  // tableSlots gives.
  InputCsect *tables = nullptr;
  std::vector<InputCsect *> tableParts;
  llvm::DenseMap<InputCsect *, std::vector<Symbol *>> tableSlots;

  // The objects whose code is not in memory (ObjFile::textLeftOut): the file
  // that has it, and where the object starts in that file. The writer reads
  // it when it writes the program.
  llvm::DenseMap<const xcoff::ObjFile *, std::pair<llvm::StringRef, uint64_t>>
      textOf;

  void reset() { *this = Ctx(); }
};

extern Ctx ctx;

void writeResult();

// Read size bytes at offset off of a file. False when it has not as many.
bool readAt(llvm::sys::fs::file_t fd, void *to, uint64_t size, uint64_t off);
} // namespace lld::pef

#endif
