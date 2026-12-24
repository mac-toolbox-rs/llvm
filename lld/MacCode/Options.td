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
