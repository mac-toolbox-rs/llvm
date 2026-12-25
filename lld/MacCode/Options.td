//===- Options.td ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

include "../PEF/CommonOptions.td"

defm code_out : Eq<"code", "<file>", "Write the code resource alone here">;
defm code_resource : Eq<"code-resource", "<type>,<id>",
    "Make one code resource of this type, not an application">;

defm segment_size : Eq<"segment-size", "<KiB>",
    "Cut the code into segments of this size, loaded when they are called">;
defm segment_order : Eq<"segment-order", "<file>",
    "The order of the functions in the segments">;
defm segment_cache : Eq<"segment-cache", "<KiB>",
    "The most memory for segments (default: what is free)">;
def segment_trace : F<"segment-trace">,
    HelpText<"Let the program write the functions that it calls">;
defm resident : Eq<"resident", "<glob>",
    "Keep these functions in memory, not in a segment">;
