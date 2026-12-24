//===- MacFile.h ------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Classic Mac OS files: resource forks and the MacBinary II container that
// carries a file's two forks and its Finder information on other systems.
//
//===----------------------------------------------------------------------===//

#ifndef LLD_PEF_MACFILE_H
#define LLD_PEF_MACFILE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lld::pef {
// The names, types and creators below are bytes of Mac OS Roman, the character
// set of the Finder, the Resource Manager and the Code Fragment Manager.

// Convert UTF-8 to Mac OS Roman. Gives nothing for text that is not UTF-8 or
// has a character that Mac OS Roman does not have.
// In `bad`, if given, it puts the first character without a place there, as
// "U+0301", or "invalid UTF-8".
std::optional<std::string> toMacRoman(llvm::StringRef utf8,
                                      std::string *bad = nullptr);

// toMacRoman for the value of an option, which an error names.
std::string macRomanOption(llvm::StringRef option, llvm::StringRef value);

// The Mac file's name: name (from --name) or, when that is empty, the output
// file's without its extension.
std::string macFileName(llvm::StringRef name, llvm::StringRef outputFile);

// Report two outputs (an option and its path) that are the same file.
void checkOutputPaths(
    llvm::ArrayRef<std::pair<llvm::StringRef, llvm::StringRef>> outputs);

struct Resource {
  std::string type; // four characters
  int16_t id;
  std::vector<uint8_t> data;
};

// A four-character code (a file type or a creator), padded with spaces.
std::string fourCC(llvm::StringRef s);

// A 'cfrg' resource that says the data fork is one PowerPC fragment, the
// application called name. stack is the size of its stack in bytes, or 0 for
// the system's default. length is the fragment's size when the data fork holds
// more after it (segments), or 0: to the end of the fork.
std::vector<uint8_t> makeCfrg(llvm::StringRef name, uint32_t stack,
                              uint32_t length = 0);

// A 'SIZE' resource: the usual flags and a memory partition of kb KiB
// (preferred) and minKB KiB (minimum).
std::vector<uint8_t> makeSize(uint32_t kb, uint32_t minKB, bool backgroundOnly);

// Reports an error when a resource starts more than 16 MiB into the data, which
// the resource map cannot say.
std::vector<uint8_t> makeResourceFork(llvm::ArrayRef<Resource> resources);

// The header of a MacBinary II file. The data fork and the resource fork come
// after it, each filled up to a multiple of 128 bytes. The dates are the time
// now, or SOURCE_DATE_EPOCH, which is an error when it is not a number.
std::vector<uint8_t> makeMacBinaryHeader(llvm::StringRef name,
                                         llvm::StringRef type,
                                         llvm::StringRef creator,
                                         uint32_t dataSize,
                                         uint32_t resourceSize);

// The whole file.
std::vector<uint8_t> makeMacBinary(llvm::StringRef name, llvm::StringRef type,
                                   llvm::StringRef creator,
                                   llvm::ArrayRef<uint8_t> dataFork,
                                   llvm::ArrayRef<uint8_t> resourceFork);
} // namespace lld::pef

#endif
