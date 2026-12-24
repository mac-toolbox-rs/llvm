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
#include <string>
#include <vector>

namespace lld::pef {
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

std::vector<uint8_t> makeResourceFork(llvm::ArrayRef<Resource> resources);

// The header of a MacBinary II file. The data fork and the resource fork come
// after it, each filled up to a multiple of 128 bytes. The dates are the time
// now, or SOURCE_DATE_EPOCH.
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
