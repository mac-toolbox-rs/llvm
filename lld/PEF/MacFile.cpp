//===- MacFile.cpp --------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MacFile.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Process.h"
#include <chrono>
#include <map>

using namespace llvm;
using namespace llvm::support::endian;

namespace lld::pef {
static void put16(std::vector<uint8_t> &v, uint16_t x) {
  v.push_back(x >> 8);
  v.push_back(x);
}

static void put32(std::vector<uint8_t> &v, uint32_t x) {
  put16(v, x >> 16);
  put16(v, x);
}

static void putBytes(std::vector<uint8_t> &v, StringRef s) {
  v.insert(v.end(), s.bytes_begin(), s.bytes_end());
}

std::string fourCC(StringRef s) {
  std::string r = s.substr(0, 4).str();
  r.resize(4, ' ');
  return r;
}

std::vector<uint8_t> makeCfrg(StringRef name, uint32_t stack, uint32_t length) {
  name = name.substr(0, 255);
  std::vector<uint8_t> v;
  // The header: reserved words, version 1, more reserved words, one member.
  put32(v, 0);
  put32(v, 0);
  put16(v, 0);
  put16(v, 1);
  for (int i = 0; i < 4; ++i)
    put32(v, 0);
  put16(v, 0);
  put16(v, 1);
  // The member: a PowerPC application in the whole data fork.
  uint32_t size = alignTo(42 + 1 + name.size(), 4);
  size_t start = v.size();
  putBytes(v, "pwpc");
  put16(v, 0);    // reserved
  v.push_back(0); // update level
  v.push_back(0);
  put32(v, 0);      // current version
  put32(v, 0);      // old definition version
  put32(v, stack);  // application stack size
  put16(v, 0);      // application library directory
  v.push_back(1);   // an application
  v.push_back(1);   // in the data fork
  put32(v, 0);      // offset
  put32(v, length); // 0: to the end of the fork
  put32(v, 0);
  put16(v, 0);
  put16(v, 0);
  put16(v, size);
  v.push_back(name.size());
  putBytes(v, name);
  v.resize(start + size);
  return v;
}

std::vector<uint8_t> makeSize(uint32_t kb, uint32_t minKB,
                              bool backgroundOnly) {
  // canBackground, doesActivateOnFGSwitch, is32BitCompatible and
  // isHighLevelEventAware.
  uint16_t flags = 0x1000 | 0x0800 | 0x0080 | 0x0040;
  if (backgroundOnly)
    flags |= 0x0400;
  std::vector<uint8_t> v;
  put16(v, flags);
  put32(v, kb * 1024);
  put32(v, minKB * 1024);
  return v;
}

std::vector<uint8_t> makeResourceFork(ArrayRef<Resource> resources) {
  std::vector<uint8_t> data;
  // Type -> (id, offset of the data), with the types in order of appearance.
  std::vector<std::string> types;
  std::map<std::string, std::vector<std::pair<int16_t, uint32_t>>> refs;
  for (const Resource &r : resources) {
    if (!refs.count(r.type))
      types.push_back(r.type);
    refs[r.type].push_back({r.id, (uint32_t)data.size()});
    put32(data, r.data.size());
    data.insert(data.end(), r.data.begin(), r.data.end());
  }

  std::vector<uint8_t> typeList, refLists;
  put16(typeList, types.size() - 1);
  uint32_t refBase = 2 + 8 * types.size();
  for (const std::string &t : types) {
    putBytes(typeList, t);
    put16(typeList, refs[t].size() - 1);
    put16(typeList, refBase + refLists.size());
    for (auto [id, off] : refs[t]) {
      put16(refLists, id);
      put16(refLists, 0xffff);         // no name
      put32(refLists, off & 0xffffff); // no attributes
      put32(refLists, 0);
    }
  }

  uint32_t mapSize = 28 + typeList.size() + refLists.size();
  std::vector<uint8_t> fork;
  put32(fork, 256);
  put32(fork, 256 + data.size());
  put32(fork, data.size());
  put32(fork, mapSize);
  fork.resize(256);
  fork.insert(fork.end(), data.begin(), data.end());
  // The map: a copy of the header, then the offsets of its two lists.
  size_t map = fork.size();
  fork.insert(fork.end(), fork.begin(), fork.begin() + 16);
  fork.resize(map + 24);
  put16(fork, 28);
  put16(fork, mapSize);
  fork.insert(fork.end(), typeList.begin(), typeList.end());
  fork.insert(fork.end(), refLists.begin(), refLists.end());
  return fork;
}

static uint16_t crc16(ArrayRef<uint8_t> b) {
  uint16_t crc = 0;
  for (uint8_t x : b) {
    crc ^= x << 8;
    for (int i = 0; i < 8; ++i)
      crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
  }
  return crc;
}

std::vector<uint8_t> makeMacBinaryHeader(StringRef name, StringRef type,
                                         StringRef creator, uint32_t dataSize,
                                         uint32_t resourceSize) {
  std::vector<uint8_t> h(128);
  name = name.substr(0, 63);
  h[1] = name.size();
  memcpy(&h[2], name.data(), name.size());
  memcpy(&h[65], fourCC(type).data(), 4);
  memcpy(&h[69], fourCC(creator).data(), 4);
  uint64_t now;
  std::optional<std::string> epoch = sys::Process::GetEnv("SOURCE_DATE_EPOCH");
  if (!epoch || StringRef(*epoch).getAsInteger(10, now))
    now = std::chrono::duration_cast<std::chrono::seconds>(
              std::chrono::system_clock::now().time_since_epoch())
              .count();
  now += 2082844800; // seconds from 1904 to 1970
  write32be(&h[83], dataSize);
  write32be(&h[87], resourceSize);
  write32be(&h[91], now);
  write32be(&h[95], now);
  h[122] = h[123] = 129;
  write16be(&h[124], crc16(ArrayRef(h).take_front(124)));
  return h;
}

std::vector<uint8_t> makeMacBinary(StringRef name, StringRef type,
                                   StringRef creator, ArrayRef<uint8_t> dfork,
                                   ArrayRef<uint8_t> rfork) {
  std::vector<uint8_t> h =
      makeMacBinaryHeader(name, type, creator, dfork.size(), rfork.size());
  for (ArrayRef<uint8_t> fork : {dfork, rfork}) {
    h.insert(h.end(), fork.begin(), fork.end());
    h.resize(alignTo(h.size(), 128));
  }
  return h;
}
} // namespace lld::pef
