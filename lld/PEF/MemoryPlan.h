//===- MemoryPlan.h ---------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The C library's memory plan (the Mac SDK's runtime/libc/include/macmem.h),
// which both classic Mac OS linkers resolve: the program's
// __mac_memory_config, 48 bytes that start with 'MEMC', says how big the
// malloc pool, the heap left to the Toolbox and the threads made at start-up
// are, or leaves them to the linker. The linker resolves every field from its
// options, the environment, the program's own values and the defaults, writes
// them back, and computes the SIZE resource from them.
//
// This is the SDK's tools/link/macres.py (memory_plan and apply_memory_plan),
// whose options, defaults, messages and results it reproduces; the SDK's
// tools/link/memory-vectors.json holds the test vectors that both pass.
//
//===----------------------------------------------------------------------===//

#ifndef LLD_PEF_MEMORYPLAN_H
#define LLD_PEF_MEMORYPLAN_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lld::pef {
enum class MemCpu { PPC, M68k };

constexpr llvm::StringLiteral memoryConfigName = "__mac_memory_config";
constexpr uint32_t memoryConfigSize = 48;

// The plan's options on the command line, as given: --pool, --pool-min,
// --toolbox, --thread-stack and --overflow-max in KiB, --threads and
// --proxies as counts, --mem-flags a comma-separated list, and
// --program-size PREF,MIN (KiB) for a SIZE resource the program defines
// itself, which replaces the linker's.
struct MemoryOptions {
  std::optional<uint64_t> fields[7]; // in the order of memoryFields
  std::optional<std::string> flags;
  std::optional<std::pair<uint64_t, uint64_t>> programSize;
};

// The names of the options above, for a driver's command-line loop.
extern const llvm::StringLiteral memoryOptionNames[9];

// Read the value of one of memoryOptionNames into o. Reports a bad value
// with error().
void setMemoryOption(llvm::StringRef opt, llvm::StringRef value,
                     MemoryOptions &o);

struct MemoryPlan {
  std::string error;               // empty when the plan works
  std::vector<std::string> notes;  // what the linker tells the user
  uint8_t bytes[memoryConfigSize]; // the resolved structure
  uint64_t sizeKB = 0, minKB = 0;  // the SIZE resource's partition
  uint64_t needKB = 0, needMinKB = 0;
};

// Resolve the plan. config is the program's structure (its magic number is
// not checked here); imageBytes what the program itself takes of the
// partition (68k: the whole image; PowerPC: the data section); stack the
// --stack option (0: the default); hasThreads whether the program defines
// pthread_create; sizeKB and minSizeKB --size and --min-size when given.
// Reads MAC_POOL and the other variables of the environment, which the
// options override.
MemoryPlan resolveMemoryPlan(MemCpu cpu, llvm::ArrayRef<uint8_t> config,
                             const MemoryOptions &options, uint64_t imageBytes,
                             uint32_t stack, bool hasThreads,
                             std::optional<uint32_t> sizeKB,
                             std::optional<uint32_t> minSizeKB);

// Resolve the plan of the structure at config (the program's bytes, at
// most memoryConfigSize of which are used), print its notes, write the
// resolved structure back and set sizeKB and minSizeKB to the SIZE
// resource's. sizeGiven says whether --size was given (sizeKB holds the
// default otherwise). Gives false after reporting an error.
bool applyMemoryPlan(MemCpu cpu, llvm::MutableArrayRef<uint8_t> config,
                     const MemoryOptions &options, uint64_t imageBytes,
                     uint32_t stack, bool hasThreads, bool sizeGiven,
                     uint32_t &sizeKB, std::optional<uint32_t> &minSizeKB);
} // namespace lld::pef

#endif
