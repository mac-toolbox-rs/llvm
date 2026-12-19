//===- MemoryPlan.cpp -----------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MemoryPlan.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Process.h"
#include <algorithm>
#include <cstring>

using namespace llvm;
using namespace llvm::support::endian;

namespace lld::pef {
namespace {
constexpr uint32_t magic = 0x4d454d43; // 'MEMC'
constexpr uint64_t KiB = 1024;

// Flags (macmem.h). The linker writes the last four.
constexpr uint16_t threadsSet = 0x0020; // threads was given: pre-make them
constexpr uint16_t proxiesSet = 0x0040; // proxies was given: pre-make them
constexpr uint16_t declaredFlag = 0x4000;
constexpr uint16_t linkedFlag = 0x8000;
constexpr uint16_t autoCount = 0xffff;

constexpr std::pair<StringLiteral, uint16_t> flagNames[] = {
    {"pool-fixed", 0x0001},
    {"no-overflow", 0x0002},
    {"strict-threads", 0x0004},
    {"no-alert", 0x0008},
    {"report", 0x0010}};

// The defaults (bytes) and the costs the partition must cover, per CPU.
// sys: what the System takes of the partition before main; perStack: a
// thread stack's overhead beyond its size.
struct Defaults {
  uint64_t pool, poolMin, toolbox, threads, proxies, perStack, sys, sizeKB;
};
constexpr Defaults ppcDefaults = {512 * KiB, 128 * KiB, 128 * KiB, 4,
                                  2,         4096,      96 * KiB,  2048};
constexpr Defaults m68kDefaults = {192 * KiB, 64 * KiB, 64 * KiB, 2,
                                   0,         10240,    16 * KiB, 1024};
constexpr uint64_t threadStackDefault = 64 * KiB;
constexpr uint64_t proxyCost = 51200;
constexpr uint64_t margin = 32 * KiB;
constexpr uint64_t mainStackDefault = 64 * KiB;

// The fields that options set, in the order of MemoryOptions::fields.
enum Field {
  Pool,
  PoolMin,
  Toolbox,
  Threads,
  ThreadStack,
  Proxies,
  OverflowMax
};
struct FieldInfo {
  StringLiteral option, env;
  uint64_t unit;
};
constexpr FieldInfo fieldInfo[] = {{"--pool", "MAC_POOL", KiB},
                                   {"--pool-min", "MAC_POOL_MIN", KiB},
                                   {"--toolbox", "MAC_TOOLBOX", KiB},
                                   {"--threads", "MAC_THREADS", 1},
                                   {"--thread-stack", "MAC_THREAD_STACK", KiB},
                                   {"--proxies", "MAC_PROXIES", 1},
                                   {"--overflow-max", "MAC_OVERFLOW_MAX", KiB}};

// A whole number, 0 or more, as Python's int() reads one.
std::optional<uint64_t> wholeNumber(StringRef s) {
  uint64_t v;
  s = s.trim();
  s.consume_front("+");
  if (s.empty() || s.getAsInteger(10, v))
    return std::nullopt;
  return v;
}

uint64_t saturatingMul(uint64_t a, uint64_t b) {
  return b && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}

uint64_t round16(uint64_t n) { return (n + 16 * KiB - 1) / (16 * KiB) * 16; }
} // namespace

const StringLiteral memoryOptionNames[9] = {
    "--pool",         "--pool-min",     "--toolbox",
    "--threads",      "--thread-stack", "--proxies",
    "--overflow-max", "--mem-flags",    "--program-size"};

void setMemoryOption(StringRef opt, StringRef value, MemoryOptions &o) {
  if (opt == "--mem-flags") {
    o.flags = value.str();
    return;
  }
  if (opt == "--program-size") {
    auto [pref, least] = value.split(',');
    std::optional<uint64_t> p = wholeNumber(pref);
    std::optional<uint64_t> m = least.trim().empty() ? p : wholeNumber(least);
    if (!p || !m)
      error("--program-size " + value + ": give PREFERRED,MINIMUM in KiB");
    else
      o.programSize = {*p, *m};
    return;
  }
  for (size_t i = 0; i < std::size(fieldInfo); ++i) {
    if (opt != fieldInfo[i].option)
      continue;
    if (std::optional<uint64_t> v = wholeNumber(value))
      o.fields[i] = *v;
    else
      error(opt + " " + value + ": give a whole number, 0 or more");
    return;
  }
}

MemoryPlan resolveMemoryPlan(MemCpu cpu, ArrayRef<uint8_t> config,
                             const MemoryOptions &options, uint64_t imageBytes,
                             uint32_t stack, bool hasThreads,
                             std::optional<uint32_t> sizeKB,
                             std::optional<uint32_t> minSizeKB) {
  const Defaults &d = cpu == MemCpu::PPC ? ppcDefaults : m68kDefaults;
  MemoryPlan m;
  memset(m.bytes, 0, sizeof(m.bytes));

  // The program's structure: magic, version, flags, pool, pool_min,
  // toolbox, threads, proxies, thread_stack, overflow_max, ...
  const uint8_t *c = config.data();
  uint64_t cfg[7] = {read32be(c + 8),  read32be(c + 12), read32be(c + 16),
                     read16be(c + 20), read32be(c + 24), read16be(c + 22),
                     read32be(c + 28)};
  uint16_t flags = read16be(c + 6) & ~(linkedFlag | threadsSet | proxiesSet);
  bool declared = flags & declaredFlag;

  // Option, then environment, then the program's structure, then the
  // defaults.
  std::optional<uint64_t> got[7];
  for (size_t i = 0; i < std::size(fieldInfo); ++i) {
    std::optional<uint64_t> v = options.fields[i];
    if (!v) {
      std::optional<std::string> e = sys::Process::GetEnv(fieldInfo[i].env);
      if (e && !e->empty()) {
        v = wholeNumber(*e);
        if (!v) {
          m.error =
              (fieldInfo[i].env + "='" + *e + "': give a whole number").str();
          return m;
        }
      }
    }
    if (v) {
      got[i] = saturatingMul(*v, fieldInfo[i].unit);
      declared = true;
    }
  }
  std::optional<std::string> flagList = options.flags;
  if (!flagList)
    flagList = sys::Process::GetEnv("MAC_MEM_FLAGS").value_or("");
  SmallVector<StringRef, 8> names;
  StringRef(*flagList).split(names, ',', -1, /*KeepEmpty=*/false);
  for (StringRef name : names) {
    name = name.trim();
    auto it =
        llvm::find_if(flagNames, [&](auto &f) { return f.first == name; });
    if (it == std::end(flagNames)) {
      std::string all;
      for (auto &f : flagNames)
        all += (all.empty() ? "" : ", ") + f.first.str();
      m.error = ("memory flag '" + name + "': give " + all).str();
      return m;
    }
    flags |= it->second;
  }

  // An option, a variable or the structure that gives a field its "the
  // default" value (0 for the sizes, 0xffff for the counts) gets the
  // default: the C library reads a size of 0 as the default too (pool.c,
  // __mac_mem_plan), so the partition must be computed with it, not with 0.
  auto pick = [&](Field f, uint64_t def, uint64_t autoValue = 0) {
    uint64_t v = got[f] ? *got[f] : cfg[f];
    if (v == autoValue && (!got[f] || autoValue == 0))
      return def;
    return v;
  };
  auto tooLarge = [&](StringRef opt, uint64_t bytes) {
    m.error = (opt + " " + Twine(bytes / KiB) + ": too large").str();
  };

  uint64_t pool = pick(Pool, d.pool) & ~uint64_t(7);
  uint64_t toolbox = pick(Toolbox, d.toolbox);
  uint64_t threadStack = pick(ThreadStack, threadStackDefault);
  uint64_t threads = pick(Threads, hasThreads ? d.threads : 0, autoCount);
  if (got[Threads] || cfg[Threads] != autoCount)
    flags |= threadsSet;
  if (threads > 0xfffe) {
    m.error = ("--threads " + Twine(threads) + ": at most 65534").str();
    return m;
  }
  uint64_t proxies = pick(Proxies, threads ? d.proxies : 0, autoCount);
  if (got[Proxies] || cfg[Proxies] != autoCount)
    flags |= proxiesSet;
  if (cpu == MemCpu::M68k) {
    proxies = 0;
    flags &= ~proxiesSet;
  }
  if (proxies > 0xfffe) {
    m.error = ("--proxies " + Twine(proxies) + ": at most 65534").str();
    return m;
  }
  uint64_t poolMin = pick(PoolMin, 0);
  if (!poolMin)
    poolMin = std::max(pool / 4, 64 * KiB);
  poolMin = std::min(poolMin, pool) & ~uint64_t(7);
  uint64_t overflowMax = pick(OverflowMax, 0);
  if (overflowMax >= 0xfffffc00)
    overflowMax = 0xffffffff;
  if (threadStack && threadStack < 16 * KiB) {
    m.error =
        ("--thread-stack " + Twine(threadStack / KiB) + ": at least 16 KiB")
            .str();
    return m;
  }
  // The structure's fields are 32 bits.
  if (pool > UINT32_MAX) {
    tooLarge("--pool", pool);
    return m;
  }
  if (toolbox > UINT32_MAX) {
    tooLarge("--toolbox", toolbox);
    return m;
  }
  if (threadStack > UINT32_MAX) {
    tooLarge("--thread-stack", threadStack);
    return m;
  }
  uint64_t mainStack = stack ? stack : mainStackDefault;

  auto need = [&](uint64_t p) {
    return d.sys + imageBytes + mainStack + p + toolbox +
           threads * (threadStack + d.perStack) + proxies * proxyCost + margin;
  };
  uint64_t needKB = round16(need(pool)), needMinKB = round16(need(poolMin));
  uint64_t pref, least;
  if (declared) {
    flags |= declaredFlag;
    pref = sizeKB ? *sizeKB : needKB;
    least = minSizeKB ? *minSizeKB
                      : (!sizeKB ? needMinKB : std::min(needMinKB, pref));
    if (sizeKB && *sizeKB < needMinKB)
      m.error = ("--size " + Twine(*sizeKB) +
                 ": the declared memory needs a partition of at least " +
                 Twine(needMinKB) + " KiB (pool " + Twine(poolMin / KiB) +
                 " KiB at the least)")
                    .str();
    else if (minSizeKB && *minSizeKB < needMinKB)
      m.error = ("--min-size " + Twine(*minSizeKB) +
                 ": the declared memory needs a partition of at least " +
                 Twine(needMinKB) + " KiB")
                    .str();
  } else {
    pref = sizeKB ? *sizeKB : std::max(needKB, d.sizeKB);
    least = minSizeKB ? *minSizeKB : pref;
    if (least < needMinKB)
      m.notes.push_back(
          ("a partition of " + Twine(least) + " KiB is below the " +
           Twine(needMinKB) + " KiB the C library's pool of " +
           Twine(poolMin / KiB) + " KiB needs; the pool shrinks to fit")
              .str());
  }
  if (options.programSize) {
    std::tie(pref, least) = *options.programSize;
    if (least < needMinKB)
      m.notes.push_back(("the program's own SIZE resource asks for " +
                         Twine(least) + " KiB, below the " + Twine(needMinKB) +
                         " KiB its memory plan needs")
                            .str());
    m.error.clear();
  }
  // The SIZE resource counts bytes in 32 bits.
  if (m.error.empty() && std::max(pref, least) > 0x3fffff)
    m.error = ("a partition of " + Twine(std::max(pref, least)) +
               " KiB: the SIZE resource holds at most 4194303 KiB")
                  .str();

  uint8_t *b = m.bytes;
  write32be(b, magic);
  write16be(b + 4, 1);
  write16be(b + 6, flags | linkedFlag);
  write32be(b + 8, pool);
  write32be(b + 12, poolMin);
  write32be(b + 16, toolbox);
  write16be(b + 20, threads);
  write16be(b + 22, proxies);
  write32be(b + 24, threadStack);
  write32be(b + 28, overflowMax);
  write32be(b + 32, pref);
  write32be(b + 36, least);
  m.sizeKB = pref;
  m.minKB = least;
  m.needKB = needKB;
  m.needMinKB = needMinKB;
  return m;
}

bool applyMemoryPlan(MemCpu cpu, MutableArrayRef<uint8_t> config,
                     const MemoryOptions &options, uint64_t imageBytes,
                     uint32_t stack, bool hasThreads, bool sizeGiven,
                     uint32_t &sizeKB, std::optional<uint32_t> &minSizeKB) {
  if (config.size() < 4 || read32be(config.data()) != magic) {
    error(memoryConfigName + " does not start with its magic number");
    return false;
  }
  // The linker writes all of it back: a smaller object (an older or
  // hand-written definition) would have the bytes after it overwritten.
  if (config.size() < memoryConfigSize) {
    error(memoryConfigName + " is " + Twine(config.size()) +
          " bytes; the C library's structure (macmem.h) is " +
          Twine(memoryConfigSize));
    return false;
  }
  MemoryPlan m = resolveMemoryPlan(
      cpu, config, options, imageBytes, stack, hasThreads,
      sizeGiven ? std::optional<uint32_t>(sizeKB) : std::nullopt, minSizeKB);
  if (!m.error.empty()) {
    error(m.error);
    return false;
  }
  for (const std::string &n : m.notes)
    message(errorHandler().logName + ": note: " + n, errorHandler().errs());
  memcpy(config.data(), m.bytes, memoryConfigSize);
  sizeKB = m.sizeKB;
  minSizeKB = m.minKB;
  return true;
}
} // namespace lld::pef
