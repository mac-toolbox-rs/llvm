//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

// This test checks the types of a dynamic exception specification, which the
// personality routine and __cxa_call_unexpected read from the type table. On
// XCOFF targets they are offsets from the TOC base.

// UNSUPPORTED: no-exceptions
// REQUIRES: c++03 || c++11 || c++14

#include <cassert>
#include <exception>

#if defined(__GNUC__)
#  pragma GCC diagnostic ignored "-Wdeprecated" // dynamic exception specifications are deprecated
#endif

struct Base {
  virtual ~Base() {}
};
struct Derived : Base {};

static int unexpected_calls;

static void throw_double() {
  ++unexpected_calls;
  throw 2.5;
}

static void throw_it(int what) throw(double, Base) {
  switch (what) {
  case 0:
    throw 1.5;
  case 1:
    throw Derived();
  default:
    throw 1; // not in the list: std::unexpected
  }
}

static int catch_it(int what) {
  try {
    throw_it(what);
  } catch (int) {
    return -2;
  } catch (Base&) {
    return 1;
  } catch (double d) {
    return d == 1.5 ? 0 : 2;
  }
  return -1;
}

int main(int, char**) {
  std::set_unexpected(throw_double);
  assert(catch_it(0) == 0);
  assert(unexpected_calls == 0);
  assert(catch_it(1) == 1);
  assert(unexpected_calls == 0);
  // The exception that the handler throws is in the list, so it goes on.
  assert(catch_it(2) == 2);
  assert(unexpected_calls == 1);

  return 0;
}
